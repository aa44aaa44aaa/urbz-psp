#include "urbz_game.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

static constexpr int GBA_W = 240;
static constexpr int GBA_H = 160;
static constexpr int HUD_H = 64;          // Real 240x32 ROM HUD at exact 2x integer scale = 480x64
static constexpr int VIEW_H = SCREEN_H - HUD_H; // 208px tall gameplay viewport

static inline uint32_t abgr(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    return (uint32_t(a) << 24) | (uint32_t(b) << 16) | (uint32_t(g) << 8) | uint32_t(r);
}

static inline uint32_t expand_abgr1555(uint16_t c) {
    uint32_t r = (c & 0x1Fu);       r = (r << 3) | (r >> 2);
    uint32_t g = ((c >> 5) & 0x1Fu); g = (g << 3) | (g >> 2);
    uint32_t b = ((c >> 10) & 0x1Fu); b = (b << 3) | (b >> 2);
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

// 10 iconic real GBA rooms extracted from master room table 0x073568
const UrbzGame::RoomMeta UrbzGame::ROOMS_META[NUM_ROOMS] = {
    { "room_19_apt",     "Apartamento de Urbania",   2, 285.0f, 270.0f,  0.0f,  0.0f },
    { "room_45_lobby",   "Torre King - Vestíbulo",   0, 195.0f, 355.0f,  0.0f,  0.0f },
    { "room_00_rooftop", "Torre King - Azotea",      0, 324.0f, 324.0f,  0.0f,  0.0f },
    { "room_16_urbania", "Plaza de Urbania",         1, 620.0f, 680.0f, 96.0f, 96.0f },
    { "room_18_office",  "Oficina de Papá Ricachón", 0, 324.0f, 244.0f,  0.0f,  0.0f },
    { "room_38_jail",    "Comisaría y Cárcel",       2, 468.0f, 228.0f,  0.0f,  0.0f },
    { "room_24_club",    "Club de Urbania",          1, 356.0f, 244.0f,  0.0f,  0.0f },
    { "room_20_duplex",  "Piso Dúplex",              2, 476.0f, 372.0f,  0.0f,  0.0f },
    { "room_13_simq",    "SimQuarter - Glasstown",   1, 748.0f, 548.0f, 64.0f, 64.0f },
    { "room_01_bayou",   "Pantano del Bayou",        2, 604.0f, 236.0f,  0.0f,  0.0f },
};

// ============================================================================
// Binary asset loaders (.utex, .u8tx, .ufnt, .urmap, .upcm, .ustr)
// ============================================================================

bool PcmClip::load(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char magic[4];
    uint32_t r = 0, n = 0;
    if (std::fread(magic, 1, 4, f) != 4 || std::memcmp(magic, "UPCM", 4) != 0) {
        std::fclose(f);
        return false;
    }
    std::fread(&r, 4, 1, f);
    std::fread(&n, 4, 1, f);
    rate = r;
    samples.resize(n);
    std::fread(samples.data(), 2, n, f);
    std::fclose(f);
    return !samples.empty();
}

bool load_utex(const std::string& path, Sprite& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char magic[4];
    uint16_t w = 0, h = 0;
    int16_t px = 0, py = 0;
    if (std::fread(magic, 1, 4, f) != 4 || std::memcmp(magic, "UTEX", 4) != 0) {
        std::fclose(f);
        return false;
    }
    std::fread(&w, 2, 1, f);
    std::fread(&h, 2, 1, f);
    std::fread(&px, 2, 1, f);
    std::fread(&py, 2, 1, f);
    out.width = w;
    out.height = h;
    out.pivot_x = px;
    out.pivot_y = py;
    out.pixels.resize(size_t(w) * size_t(h));
    std::fread(out.pixels.data(), 4, out.pixels.size(), f);
    std::fclose(f);
    return true;
}

bool load_u8tx(const std::string& path, IndexedSprite& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char magic[4];
    uint16_t w = 0, h = 0;
    int16_t px = 0, py = 0;
    if (std::fread(magic, 1, 4, f) != 4 || std::memcmp(magic, "U8TX", 4) != 0) {
        std::fclose(f);
        return false;
    }
    std::fread(&w, 2, 1, f);
    std::fread(&h, 2, 1, f);
    std::fread(&px, 2, 1, f);
    std::fread(&py, 2, 1, f);
    out.width = w;
    out.height = h;
    out.pivot_x = px;
    out.pivot_y = py;
    out.indices.resize(size_t(w) * size_t(h));
    std::fread(out.indices.data(), 1, out.indices.size(), f);
    std::fclose(f);
    return true;
}

bool GbaFont::load(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char magic[4];
    uint16_t gdata_len = 0;
    if (std::fread(magic, 1, 4, f) != 4 || std::memcmp(magic, "UFNT", 4) != 0) {
        std::fclose(f);
        return false;
    }
    std::fread(&first, 2, 1, f);
    std::fread(&last, 2, 1, f);
    std::fread(&height, 2, 1, f);
    std::fread(&gdata_len, 2, 1, f);
    size_t n = size_t(last - first + 1);
    widths.resize(n);
    offsets.resize(n);
    data.resize(gdata_len);
    std::fread(widths.data(), 1, n, f);
    std::fread(offsets.data(), 2, n, f);
    std::fread(data.data(), 1, gdata_len, f);
    std::fclose(f);
    return true;
}

static std::vector<uint8_t> utf8_to_gba_codes(const std::string& s) {
    std::vector<uint8_t> out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        uint8_t c = static_cast<uint8_t>(s[i]);
        if (c < 0x80) {
            out.push_back(c);
            i += 1;
        } else if (c == 0xC2 && i + 1 < s.size()) {
            uint8_t n = static_cast<uint8_t>(s[i + 1]);
            if (n == 0xA1) out.push_back(0x7D);      // ¡
            else if (n == 0xBF) out.push_back(0x7E); // ¿
            else if (n == 0xA7) out.push_back('$');  // §
            else if (n == 0xBA) out.push_back(0xB5); // º
            else if (n == 0xAA) out.push_back(0xB6); // ª
            else out.push_back(' ');
            i += 2;
        } else if (c == 0xC3 && i + 1 < s.size()) {
            uint8_t n = static_cast<uint8_t>(s[i + 1]);
            switch (n) {
                case 0x81: out.push_back(0x80); break;
                case 0x89: out.push_back(0x88); break;
                case 0x8D: out.push_back(0x8C); break;
                case 0x91: out.push_back(0x8F); break;
                case 0x93: out.push_back(0x91); break;
                case 0x9A: out.push_back(0x97); break;
                case 0xA0: out.push_back(0x9A); break;
                case 0xA1: out.push_back(0x9B); break;
                case 0xA7: out.push_back(0xA1); break;
                case 0xA9: out.push_back(0xA3); break;
                case 0xAD: out.push_back(0xA7); break;
                case 0xB1: out.push_back(0xAA); break;
                case 0xB3: out.push_back(0xAC); break;
                case 0xBA: out.push_back(0xB2); break;
                case 0xBC: out.push_back(0xB4); break;
                default:   out.push_back('?');  break;
            }
            i += 2;
        } else {
            i += 1;
        }
    }
    return out;
}

int GbaFont::measure(const std::string& utf8, int scale) const {
    if (widths.empty()) return 0;
    auto codes = utf8_to_gba_codes(utf8);
    int w = 0;
    for (uint8_t code : codes) {
        if (code >= first && code <= last) w += widths[code - first] * scale;
    }
    return w;
}

bool RealRoom::load(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char magic[4];
    uint16_t w = 0, h = 0, cw = 0, ch = 0;
    if (std::fread(magic, 1, 4, f) != 4 || std::memcmp(magic, "URMP", 4) != 0) {
        std::fclose(f);
        return false;
    }
    std::fread(&w, 2, 1, f);
    std::fread(&h, 2, 1, f);
    std::fread(&cw, 2, 1, f);
    std::fread(&ch, 2, 1, f);
    width = w;
    height = h;
    col_w = cw;
    col_h = ch;
    bg16.resize(size_t(w) * size_t(h));
    fg16.resize(size_t(w) * size_t(h));
    col_grid.resize(size_t(cw) * size_t(ch));
    std::fread(bg16.data(), 2, bg16.size(), f);
    std::fread(fg16.data(), 2, fg16.size(), f);
    std::fread(col_grid.data(), 1, col_grid.size(), f);
    std::fclose(f);
    return true;
}

uint8_t RealRoom::collision_at(int px, int py) const {
    int gx = px / 8;
    int gy = py / 8;
    if (gx < 0 || gy < 0 || gx >= col_w || gy >= col_h) return 3;
    return col_grid[size_t(gy) * size_t(col_w) + size_t(gx)];
}

bool RealRoom::is_walkable(int px, int py) const {
    uint8_t v = collision_at(px, py);
    return (v == 0 || v == 1 || v == 37 || v == 65 || v == 67);
}

bool StringBank::load(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz < 8) { std::fclose(f); return false; }
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    std::fread(buf.data(), 1, buf.size(), f);
    std::fclose(f);
    if (std::memcmp(buf.data(), "USTR", 4) != 0) return false;

    uint32_t count = 0;
    std::memcpy(&count, buf.data() + 4, 4);
    strings.clear();
    strings.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t off = 0;
        std::memcpy(&off, buf.data() + 8 + i * 4, 4);
        if (off < buf.size()) strings.emplace_back(reinterpret_cast<const char*>(buf.data() + off));
        else strings.emplace_back("");
    }
    return true;
}

const std::string& StringBank::get(size_t idx) const {
    static const std::string empty;
    return idx < strings.size() ? strings[idx] : empty;
}

// ============================================================================
// Save / Load System (PC & PSP Memory Stick compatible)
// ============================================================================

struct SaveHeader {
    char magic[4]; // "USAV"
    uint32_t version;
    int32_t gender, skin_tone, hair_style, hair_color, shirt_color, pants_color;
    int32_t cur_room, simoleons;
    float px, py, game_minutes;
    float motives[8];
    uint32_t num_npcs;
    uint32_t num_bought;
    char player_name[24];
};

struct SavedFurn {
    int32_t room_idx;
    float x, y;
    int32_t furn_id;
};

bool UrbzGame::save_game() const {
    if (save_path_.empty()) return false;
    FILE* f = std::fopen(save_path_.c_str(), "wb");
    if (!f) return false;

    std::vector<SavedFurn> bought;
    for (const auto& o : objects_) {
        if (o.user_bought) bought.push_back({ o.room_idx, o.x, o.y, o.furn_id });
    }

    SaveHeader hdr{};
    std::memcpy(hdr.magic, "USAV", 4);
    hdr.version = 1;
    hdr.gender = player_app_.gender;
    hdr.skin_tone = player_app_.skin_tone;
    hdr.hair_style = player_app_.hair_style;
    hdr.hair_color = player_app_.hair_color;
    hdr.shirt_color = player_app_.shirt_color;
    hdr.pants_color = player_app_.pants_color;
    hdr.cur_room = cur_room_;
    hdr.simoleons = simoleons_;
    hdr.px = px_;
    hdr.py = py_;
    hdr.game_minutes = game_minutes_;
    for (int i = 0; i < 8; ++i) hdr.motives[i] = motives_[i];
    hdr.num_npcs = static_cast<uint32_t>(npcs_.size());
    hdr.num_bought = static_cast<uint32_t>(bought.size());
    std::snprintf(hdr.player_name, sizeof(hdr.player_name), "%s", player_app_.name.c_str());

    std::fwrite(&hdr, sizeof(hdr), 1, f);
    for (const auto& n : npcs_) {
        int32_t rel = n.relation;
        std::fwrite(&rel, sizeof(rel), 1, f);
    }
    if (!bought.empty()) {
        std::fwrite(bought.data(), sizeof(SavedFurn), bought.size(), f);
    }
    std::fclose(f);
    return true;
}

bool UrbzGame::load_game() {
    if (save_path_.empty()) return false;
    FILE* f = std::fopen(save_path_.c_str(), "rb");
    if (!f) return false;

    SaveHeader hdr{};
    if (std::fread(&hdr, sizeof(hdr), 1, f) != 1 || std::memcmp(hdr.magic, "USAV", 4) != 0 || hdr.version != 1) {
        std::fclose(f);
        return false;
    }

    player_app_.gender = std::clamp<int>(hdr.gender, 0, 1);
    player_app_.skin_tone = std::clamp<int>(hdr.skin_tone, 0, 3);
    player_app_.hair_style = std::clamp<int>(hdr.hair_style, 0, 3);
    player_app_.hair_color = std::clamp<int>(hdr.hair_color, 0, 5);
    player_app_.shirt_color = std::clamp<int>(hdr.shirt_color, 0, 5);
    player_app_.pants_color = std::clamp<int>(hdr.pants_color, 0, 4);
    hdr.player_name[23] = '\0';
    player_app_.name = hdr.player_name[0] ? hdr.player_name : "Urb";

    simoleons_ = hdr.simoleons;
    game_minutes_ = hdr.game_minutes;
    for (int i = 0; i < 8; ++i) motives_[i] = std::clamp(hdr.motives[i], 0.05f, 1.0f);

    populate_rooms();
    for (uint32_t i = 0; i < hdr.num_npcs; ++i) {
        int32_t rel = 25;
        std::fread(&rel, sizeof(rel), 1, f);
        if (i < npcs_.size()) npcs_[i].relation = std::clamp<int>(rel, 0, 100);
    }
    for (uint32_t i = 0; i < hdr.num_bought && i < 64; ++i) {
        SavedFurn sf{};
        if (std::fread(&sf, sizeof(sf), 1, f) == 1 && sf.furn_id >= 0 && sf.furn_id < 86) {
            objects_.push_back({ sf.room_idx, sf.x, sf.y, 13.0f, sf.furn_id,
                                 "Mueble #" + std::to_string(sf.furn_id + 1),
                                 "Usar mueble", 42, 7, 0.25f, 1.3f, -1, true });
        }
    }
    std::fclose(f);

    set_room(hdr.cur_room, false);
    if (cur_room_data_.is_walkable(static_cast<int>(hdr.px), static_cast<int>(hdr.py))) {
        px_ = hdr.px;
        py_ = hdr.py;
    }
    return true;
}

// ============================================================================
// Audio Mixer (Real Krawall GBA Soundtrack + SFX, 22050Hz PC & 44100Hz PSP!)
// ============================================================================

void UrbzGame::play_bgm(int bgm_idx) {
    if (bgm_idx < 0 || bgm_idx >= 3) return;
    if (cur_bgm_.load(std::memory_order_relaxed) != bgm_idx) {
        cur_bgm_.store(bgm_idx, std::memory_order_relaxed);
        bgm_pos_.store(0, std::memory_order_relaxed);
    }
}

void UrbzGame::play_sfx(int sfx_idx) {
    if (!audio_ready_ || sfx_idx < 0 || sfx_idx >= 4) return;
    if (sfx_clips_[sfx_idx].samples.empty()) return;
    int slot = sfx_rr_;
    sfx_rr_ = (sfx_rr_ + 1) & 3;
    sfx_voices_[slot].pos.store(0, std::memory_order_relaxed);
    sfx_voices_[slot].clip_idx.store(sfx_idx, std::memory_order_release);
}

void UrbzGame::mix_audio(int16_t* stereo_out, int frames, int output_rate) {
    if (!audio_ready_ || frames <= 0) {
        std::memset(stereo_out, 0, size_t(frames) * 4);
        return;
    }
    // Ratio = 1 on PC (22050 Hz) or 2 on PSP (44100 Hz native sceAudio)
    const int repeat = (output_rate >= 40000) ? 2 : 1;
    int out_i = 0;
    while (out_i < frames) {
        int32_t acc = 0;

        // Mix active looping Krawall BGM
        int bi = cur_bgm_.load(std::memory_order_relaxed);
        if (bi >= 0 && bi < 3 && !bgm_clips_[bi].samples.empty()) {
            const auto& s = bgm_clips_[bi].samples;
            int p = bgm_pos_.load(std::memory_order_relaxed);
            if (p < 0 || p >= static_cast<int>(s.size())) p = 0;
            acc += (static_cast<int32_t>(s[p]) * 180) >> 8; // Pleasant music volume
            ++p;
            if (p >= static_cast<int>(s.size())) p = 0;
            bgm_pos_.store(p, std::memory_order_relaxed);
        }

        // Mix up to 4 concurrent ROM SFX
        for (int v = 0; v < 4; ++v) {
            int ci = sfx_voices_[v].clip_idx.load(std::memory_order_acquire);
            if (ci < 0 || ci >= 4) continue;
            const auto& s = sfx_clips_[ci].samples;
            int p = sfx_voices_[v].pos.load(std::memory_order_relaxed);
            if (p >= 0 && p < static_cast<int>(s.size())) {
                acc += (static_cast<int32_t>(s[p]) * 200) >> 8;
                sfx_voices_[v].pos.store(p + 1, std::memory_order_relaxed);
            } else {
                sfx_voices_[v].clip_idx.store(-1, std::memory_order_relaxed);
            }
        }

        int16_t clamped = static_cast<int16_t>(std::clamp<int32_t>(acc, -32767, 32767));
        for (int r = 0; r < repeat && out_i < frames; ++r) {
            stereo_out[out_i * 2]     = clamped;
            stereo_out[out_i * 2 + 1] = clamped;
            ++out_i;
        }
    }
}

void UrbzGame::show_toast(const std::string& msg, float dur) {
    toast_text_ = msg;
    toast_timer_ = dur;
}

// ============================================================================
// Direction & Palette Builders
// ============================================================================

static void vec_to_dir5(float mx, float my, int& dir5, bool& flip_x) {
    float ang = std::atan2(my, mx);
    int oct = static_cast<int>(std::floor((ang + 3.14159265f / 8.0f) / (3.14159265f / 4.0f)));
    oct = ((oct % 8) + 8) % 8;
    switch (oct) {
        case 6: dir5 = 0; flip_x = false; break;
        case 7: dir5 = 1; flip_x = false; break;
        case 0: dir5 = 2; flip_x = false; break;
        case 1: dir5 = 3; flip_x = false; break;
        case 2: dir5 = 4; flip_x = false; break;
        case 3: dir5 = 3; flip_x = true;  break;
        case 4: dir5 = 2; flip_x = true;  break;
        case 5: dir5 = 1; flip_x = true;  break;
        default: dir5 = 4; flip_x = false; break;
    }
}

void UrbzGame::build_character_palettes(const UrbAppearance& app,
                                        std::array<uint32_t, 16>& out_body,
                                        std::array<uint32_t, 16>& out_head) const {
    static const uint32_t SKINS[4][3] = {
        { abgr(248, 206, 174), abgr(220, 166, 128), abgr(176, 118, 84) },
        { abgr(230, 178, 134), abgr(198, 138, 92),  abgr(152, 96, 60)  },
        { abgr(196, 136, 94),  abgr(160, 102, 66),  abgr(118, 70, 42)  },
        { abgr(142, 92, 62),   abgr(110, 68, 44),   abgr(76, 44, 28)   },
    };
    static const uint32_t HAIRS[6][3] = {
        { abgr(118, 72, 38),   abgr(84, 48, 24),    abgr(52, 28, 14)   },
        { abgr(244, 212, 104), abgr(206, 164, 58),  abgr(156, 116, 32) },
        { abgr(204, 72, 42),   abgr(156, 44, 24),   abgr(108, 26, 14)  },
        { abgr(58, 60, 74),    abgr(36, 38, 48),    abgr(20, 20, 28)   },
        { abgr(48, 156, 232),  abgr(28, 108, 184),  abgr(18, 68, 124)  },
        { abgr(218, 78, 164),  abgr(168, 44, 118),  abgr(116, 26, 78)  },
    };
    static const uint32_t SHIRTS[6][4] = {
        { abgr(56, 224, 68),   abgr(32, 184, 42),   abgr(18, 132, 26),  abgr(10, 82, 16)   },
        { abgr(236, 78, 68),   abgr(192, 46, 38),   abgr(138, 28, 24),  abgr(86, 16, 14)   },
        { abgr(72, 152, 244),  abgr(44, 108, 198),  abgr(26, 72, 142),  abgr(16, 44, 92)   },
        { abgr(178, 92, 236),  abgr(134, 56, 188),  abgr(92, 34, 136),  abgr(56, 18, 86)   },
        { abgr(248, 164, 44),  abgr(212, 122, 24),  abgr(158, 82, 14),  abgr(102, 50, 10)  },
        { abgr(236, 236, 242), abgr(192, 192, 204), abgr(142, 142, 158),abgr(92, 92, 108)  },
    };
    static const uint32_t PANTS[5][4] = {
        { abgr(152, 72, 36),   abgr(114, 48, 22),   abgr(80, 32, 14),   abgr(48, 18, 10)   },
        { abgr(74, 116, 174),  abgr(52, 84, 134),   abgr(34, 58, 96),   abgr(22, 36, 62)   },
        { abgr(84, 84, 94),    abgr(58, 58, 66),    abgr(38, 38, 44),   abgr(22, 22, 26)   },
        { abgr(182, 156, 114), abgr(144, 118, 82),  abgr(106, 84, 56),  abgr(72, 54, 34)   },
        { abgr(162, 54, 82),   abgr(122, 34, 58),   abgr(84, 22, 38),   abgr(52, 12, 24)   },
    };

    const auto& sk = SKINS[std::clamp(app.skin_tone, 0, 3)];
    const auto& hr = HAIRS[std::clamp(app.hair_color, 0, 5)];
    const auto& sh = SHIRTS[std::clamp(app.shirt_color, 0, 5)];
    const auto& pn = PANTS[std::clamp(app.pants_color, 0, 4)];
    const uint32_t outline = abgr(26, 18, 24);

    out_head.fill(0);
    out_head[1] = sk[0]; out_head[2] = sk[1]; out_head[3] = sk[2];
    out_head[4] = abgr(74, 46, 36); out_head[5] = abgr(44, 26, 22);
    out_head[6] = abgr(120, 74, 58); out_head[7] = abgr(240, 240, 245);
    out_head[8] = hr[0]; out_head[9] = hr[1]; out_head[10] = hr[2];
    out_head[11] = hr[1]; out_head[12] = hr[2]; out_head[13] = sk[2]; out_head[14] = outline;
    out_head[15] = outline;

    out_body.fill(0);
    if (app.gender == 0) {
        out_body[1] = abgr(168, 178, 232); out_body[2] = abgr(116, 126, 186); out_body[3] = abgr(72, 80, 132);
        out_body[4] = sh[0]; out_body[5] = sh[1]; out_body[6] = sh[2]; out_body[7] = sh[3];
        out_body[8] = sk[0]; out_body[9] = sk[1]; out_body[10] = sk[2];
        out_body[11] = pn[0]; out_body[12] = pn[1]; out_body[13] = pn[2]; out_body[14] = pn[3];
        out_body[15] = outline;
    } else {
        out_body[1] = sk[0]; out_body[2] = sk[1]; out_body[3] = sk[2];
        out_body[4] = sh[0]; out_body[5] = sh[1]; out_body[6] = sh[2]; out_body[7] = sh[3];
        out_body[8] = sk[0]; out_body[9] = sk[1]; out_body[10] = sk[2];
        out_body[11] = pn[0]; out_body[12] = pn[1]; out_body[13] = pn[2]; out_body[14] = pn[3];
        out_body[15] = outline;
    }
}

// ============================================================================
// Init, Screen Switch & Dynamic Room Population
// ============================================================================

bool UrbzGame::init(const std::string& asset_dir, const std::string& save_path) {
    asset_dir_ = asset_dir;
    save_path_ = save_path;
    gba_fb_.assign(GBA_W * GBA_H, 0xFF000000u);

    // Check if save file already exists
    if (FILE* sf = std::fopen(save_path_.c_str(), "rb")) {
        char m[4]{};
        if (std::fread(m, 1, 4, sf) == 4 && std::memcmp(m, "USAV", 4) == 0) {
            has_save_ = true;
            title_cursor_ = 0; // Default to "Continuar"
        }
        std::fclose(sf);
    }

    texts_.load(asset_dir + "/strings_es.ustr");

    // 1. Real GBA proportional bitmap fonts (.ufnt)
    if (!font_hud_.load(asset_dir + "/fonts/font_hud_9.ufnt") ||
        !font_ui_.load(asset_dir + "/fonts/font_ui_10.ufnt") ||
        !font_big_.load(asset_dir + "/fonts/font_big_16.ufnt")) {
        std::fprintf(stderr, "Error cargando fuentes reales GBA (.ufnt) desde %s/fonts\n", asset_dir.c_str());
        return false;
    }

    // 2. Real ROM UI screens & sprites
    char path_buf[256];
    load_utex(asset_dir + "/ui/title_bg.utex", ui_title_bg_);
    for (int i = 0; i < 5; ++i) {
        std::snprintf(path_buf, sizeof(path_buf), "%s/ui/title_static_%d.utex", asset_dir.c_str(), i);
        load_utex(path_buf, ui_title_static_[i]);
    }
    load_utex(asset_dir + "/ui/title_logo_es.utex", ui_title_logo_es_);
    load_utex(asset_dir + "/ui/create_bg_tile.utex", ui_create_bg_tile_);
    load_utex(asset_dir + "/ui/create_frame.utex", ui_create_frame_);
    load_utex(asset_dir + "/ui/create_sel_bar.utex", ui_create_sel_bar_);
    load_utex(asset_dir + "/ui/btn_a.utex", ui_btn_a_);
    load_utex(asset_dir + "/ui/hud_bottom.utex", ui_hud_bottom_);
    load_utex(asset_dir + "/ui/menu_actions.utex", ui_menu_actions_);
    load_utex(asset_dir + "/ui/menu_buy.utex", ui_menu_buy_);
    load_utex(asset_dir + "/ui/dialog_box.utex", ui_dialog_box_);
    load_utex(asset_dir + "/ui/bubble_excl.utex", ui_bubble_excl_);
    for (int i = 0; i < 8; ++i) {
        std::snprintf(path_buf, sizeof(path_buf), "%s/ui/plumbob_%d.utex", asset_dir.c_str(), i);
        load_utex(path_buf, ui_plumbob_[i]);
    }

    // 3. Real 3D-rendered NPC portraits (0x00F9)
    for (int i = 0; i < 20; ++i) {
        std::snprintf(path_buf, sizeof(path_buf), "%s/portraits/portrait_%02d.utex", asset_dir.c_str(), i);
        load_utex(path_buf, portraits_[i]);
    }

    // 4. Real Krawall GBA Soundtrack & SFX (.upcm)
    bgm_clips_[0].load(asset_dir + "/audio/bgm_title.upcm");
    bgm_clips_[1].load(asset_dir + "/audio/bgm_urbania.upcm");
    bgm_clips_[2].load(asset_dir + "/audio/bgm_chill.upcm");
    sfx_clips_[0].load(asset_dir + "/audio/sfx_click.upcm");
    sfx_clips_[1].load(asset_dir + "/audio/sfx_confirm.upcm");
    sfx_clips_[2].load(asset_dir + "/audio/sfx_cash.upcm");
    sfx_clips_[3].load(asset_dir + "/audio/sfx_talk.upcm");
    audio_ready_ = true;

    // 5. Indexed Male & Female character sprites (.u8tx)
    const char* g_names[2] = { "male", "female" };
    for (int g = 0; g < 2; ++g) {
        for (int d = 0; d < 5; ++d) {
            std::snprintf(path_buf, sizeof(path_buf), "%s/sprites/chars/%s_body_idle_d%d_f00.u8tx",
                          asset_dir.c_str(), g_names[g], d);
            load_u8tx(path_buf, genders_[g].body_idle[d]);
            for (int f = 0; f < 12; ++f) {
                std::snprintf(path_buf, sizeof(path_buf), "%s/sprites/chars/%s_body_walk_d%d_f%02d.u8tx",
                              asset_dir.c_str(), g_names[g], d, f);
                IndexedSprite sp;
                if (load_u8tx(path_buf, sp)) genders_[g].body_walk[d].push_back(std::move(sp));
            }
            for (int h = 0; h < 4; ++h) {
                std::snprintf(path_buf, sizeof(path_buf), "%s/sprites/chars/%s_hair%d_idle_d%d_f00.u8tx",
                              asset_dir.c_str(), g_names[g], h, d);
                load_u8tx(path_buf, genders_[g].head_idle[h][d]);
                for (int f = 0; f < 12; ++f) {
                    std::snprintf(path_buf, sizeof(path_buf), "%s/sprites/chars/%s_hair%d_walk_d%d_f%02d.u8tx",
                                  asset_dir.c_str(), g_names[g], h, d, f);
                    IndexedSprite sp;
                    if (load_u8tx(path_buf, sp)) genders_[g].head_walk[h][d].push_back(std::move(sp));
                }
            }
        }
        std::snprintf(path_buf, sizeof(path_buf), "%s/sprites/chars/%s_body_act_d4_f00.u8tx",
                      asset_dir.c_str(), g_names[g]);
        IndexedSprite ab;
        if (load_u8tx(path_buf, ab)) genders_[g].body_act.push_back(std::move(ab));
        for (int h = 0; h < 4; ++h) {
            std::snprintf(path_buf, sizeof(path_buf), "%s/sprites/chars/%s_hair%d_act_d4_f00.u8tx",
                          asset_dir.c_str(), g_names[g], h);
            IndexedSprite ah;
            if (load_u8tx(path_buf, ah)) genders_[g].head_act[h].push_back(std::move(ah));
        }
    }

    // 6. All 86 natural-palette ROM furniture sprites (.utex)
    furn_sprites_.resize(86);
    for (int i = 0; i < 86; ++i) {
        std::snprintf(path_buf, sizeof(path_buf), "%s/sprites/furniture/furn_%02d.utex", asset_dir.c_str(), i);
        load_utex(path_buf, furn_sprites_[i]);
    }

    player_app_ = { 0, 0, 2, 0, 0, 0, "Urb" };
    populate_rooms();
    set_room(0, false);
    play_bgm(0); // Title theme!
    return true;
}

void UrbzGame::set_screen(GameScreen s) {
    screen_ = s;
    if (s == GameScreen::TITLE) play_bgm(0);
    else if (s == GameScreen::CREATE_A_BOD) play_bgm(1);
    else play_bgm(ROOMS_META[cur_room_].bgm_idx);
}

void UrbzGame::force_dialog_preview() {
    for (size_t i = 0; i < npcs_.size(); ++i) {
        if (npcs_[i].room_idx == cur_room_) {
            dialog_open_ = true;
            dialog_title_ = npcs_[i].name;
            dialog_text_ = npcs_[i].line_chat;
            dialog_portrait_ = npcs_[i].portrait_idx;
            return;
        }
    }
}

void UrbzGame::populate_rooms() {
    objects_.clear();
    npcs_.clear();

    // --- ROOM 0: Apartamento de Urbania (Room 19) ---
    objects_.push_back({ 0, 415.0f, 160.0f, 15.0f, 79, "Ordenador",       "Usar ordenador",  45, 6, 0.40f, 1.8f, -1, false });
    objects_.push_back({ 0, 355.0f, 195.0f, 14.0f, 57, "Sillón urbano",   "Descansar",       42, 4, 0.38f, 1.5f, -1, false });
    objects_.push_back({ 0, 152.0f, 268.0f, 14.0f, 3,  "Mesa de cocina",  "Comer algo",      44, 0, 0.44f, 1.6f, -1, false });
    objects_.push_back({ 0, 262.0f, 196.0f, 12.0f, 14, "Espejo de baño",  "Arreglarse",      43, 1, 0.46f, 1.6f, -1, false });
    objects_.push_back({ 0, 306.0f, 288.0f, 14.0f, 81, "Máquina Arcade",  "Jugar arcade",    46, 6, 0.42f, 1.7f, -1, false });
    objects_.push_back({ 0, 445.0f, 190.0f, 12.0f, 9,  "Planta tropical", "Regar planta",    42, 7, 0.28f, 1.2f, -1, false });
    objects_.push_back({ 0, 210.0f, 358.0f, 0.0f,  -1, "Puerta salida",   "Ir a Torre King", -1, -2, 0.0f, 0.0f, 1, false });

    npcs_.push_back({ 0, 345.0f, 245.0f, 3, true, "Giusseppe Mezzoalto", 10,
        { 0, 1, 3, 3, 5, 2, "Giusseppe" }, 28, 0.0f,
        "¡Eh, colega! Este piso tiene potencial, pero primero pásate por Torre King a ganarte unos Simoleons.",
        "¡Jaja! Con ese humor podrías venderle aire a Papá Ricachón.",
        "¡Gracias! Ese estilo tuyo va a romper las calles de Urbania." });

    // --- ROOM 1: Torre King - Vestíbulo (Room 45) ---
    objects_.push_back({ 1, 245.0f, 295.0f, 0.0f, -1, "Tablón de trabajos",  "Consultar trabajos", 46, 6, 0.25f, 1.4f, -1, false });
    objects_.push_back({ 1, 295.0f, 330.0f, 0.0f, -1, "Ordenador recepción", "Trabajar (+$45)",    45, 6, 0.35f, 1.6f, -1, false });
    objects_.push_back({ 1, 118.0f, 368.0f, 0.0f, -1, "Sofá del vestíbulo",  "Descansar",          42, 4, 0.35f, 1.4f, -1, false });
    objects_.push_back({ 1, 355.0f, 200.0f, 0.0f, -1, "Ascensor Azotea",     "Subir a la Azotea",  -1, -2, 0.0f, 0.0f, 2, false });
    objects_.push_back({ 1, 140.0f, 395.0f, 0.0f, -1, "Salida a la calle",   "Salir a Urbania",    -1, -2, 0.0f, 0.0f, 3, false });

    npcs_.push_back({ 1, 225.0f, 325.0f, 3, false, "Lily Gates", 17,
        { 1, 0, 3, 1, 2, 1, "Lily Gates" }, 35, 0.0f,
        "¡Bienvenido a Torre King! Usa el ordenador para trabajar o sube las escaleras hacia la azotea.",
        "¡Jajaja! Me alegraste la guardia en recepción.",
        "¡Qué amable eres! Te irá genial aquí en Miniópolis." });

    npcs_.push_back({ 1, 260.0f, 195.0f, 4, false, "Lincoln Broadsheet", 16,
        { 0, 0, 2, 0, 4, 0, "Lincoln" }, 30, 0.0f,
        "Soy Lincoln, del periódico local. Si ves a Papá Ricachón en la azotea, ten mucho cuidado con él...",
        "¡Buenísimo! Lo voy a publicar en la columna de humor de mañana.",
        "Gracias por el apoyo. El periodismo independiente necesita amigos como tú." });

    // --- ROOM 2: Torre King - Azotea (Room 0) ---
    objects_.push_back({ 2, 275.0f, 330.0f, 0.0f, -1, "Ascensor", "Bajar al Vestíbulo", -1, -2, 0.0f, 0.0f, 1, false });
    npcs_.push_back({ 2, 360.0f, 300.0f, 3, true, "Papá Ricachón", 5,
        { 0, 0, 1, 3, 5, 2, "Papá Ricachón" }, 10, 0.0f,
        "¡Ajá! ¿Así que tú eres el nuevo limpiacristales? ¡Esta torre y toda Miniópolis pronto serán mías!",
        "¿Un chiste? ¡El tiempo es oro y tú me estás haciendo perder millones!",
        "Hmph... al menos sabes reconocer el verdadero poder cuando lo ves." });

    // --- ROOM 3: Plaza de Urbania (Room 16) ---
    objects_.push_back({ 3, 575.0f, 695.0f, 0.0f, -1, "Portal Apartamento", "Entrar al piso",  -1, -2, 0.0f, 0.0f, 0, false });
    objects_.push_back({ 3, 665.0f, 695.0f, 0.0f, -1, "Torre King",         "Ir al Vestíbulo", -1, -2, 0.0f, 0.0f, 1, false });
    npcs_.push_back({ 3, 650.0f, 650.0f, 4, false, "Darius", 6,
        { 0, 3, 1, 3, 2, 2, "Darius" }, 45, 0.0f,
        "¡Qué pasa en Urbania! Si quieres ganarte respeto en las calles, pásate por el Club y habla con todos.",
        "¡Jaja, qué buena! Tienes el flow perfecto para esta ciudad.",
        "¡Respeto total! Con esa actitud llegarás lejos en Miniópolis." });

    // --- ROOM 4: Oficina de Papá Ricachón (Room 18) ---
    objects_.push_back({ 4, 280.0f, 255.0f, 0.0f, -1, "Salida Oficina", "Volver a Torre King", -1, -2, 0.0f, 0.0f, 1, false });
    npcs_.push_back({ 4, 355.0f, 235.0f, 3, true, "Misty Waters", 15,
        { 1, 0, 3, 1, 3, 4, "Misty Waters" }, 32, 0.0f,
        "Esta es la planta ejecutiva de Torre King. ¡Mantén tu reputación alta si quieres acceder al club VIP!",
        "¡Jiji! Qué gracioso eres, deberías venir a mis fiestas.",
        "¡Oh, qué dulce! Tu look también es súper elegante." });

    // --- ROOM 5: Comisaría y Cárcel (Room 38) ---
    objects_.push_back({ 5, 420.0f, 235.0f, 0.0f, -1, "Salida Comisaría", "Volver a Urbania", -1, -2, 0.0f, 0.0f, 3, false });
    npcs_.push_back({ 5, 505.0f, 222.0f, 3, true, "Luthor Bigbucks", 11,
        { 0, 1, 1, 3, 2, 2, "Luthor" }, 15, 0.0f,
        "No te metas en líos con la policía de Urbania o acabarás pasando la noche aquí dentro.",
        "Ja... bueno, supongo que eso tuvo algo de gracia.",
        "Hm, no estás mal para ser un novato en la ciudad." });

    // --- ROOM 6: Club de Urbania (Room 24) ---
    objects_.push_back({ 6, 315.0f, 255.0f, 0.0f, -1, "Salida del Club", "Volver a Urbania", -1, -2, 0.0f, 0.0f, 3, false });
    npcs_.push_back({ 6, 390.0f, 235.0f, 3, true, "Roxanna Moxie", 4,
        { 1, 0, 2, 2, 1, 2, "Roxanna" }, 40, 0.0f,
        "¡Bienvenidos al club! Aquí se reúne la gente con más estilo y creatividad de toda Urbania.",
        "¡Jajaja! ¡Ese humor eléctrico me encanta!",
        "¡Gracias! ¡Tu look destaca muchísimo bajo estas luces!" });

    // --- ROOM 7: Piso Dúplex (Room 20) ---
    objects_.push_back({ 7, 430.0f, 380.0f, 0.0f, -1, "Puerta Dúplex", "Volver a Urbania", -1, -2, 0.0f, 0.0f, 3, false });
    npcs_.push_back({ 7, 515.0f, 360.0f, 3, true, "Ewan Watahmee", 8,
        { 0, 1, 3, 0, 2, 1, "Ewan" }, 35, 0.0f,
        "¡Aloha! Si ahorras suficientes Simoleons podrás mudarte a un dúplex de lujo como este.",
        "¡Jajaja! ¡Qué buena onda traes hoy!",
        "¡Eres un crack! Pásate cuando quieras a relajarte." });

    // --- ROOM 8: SimQuarter / Glasstown (Room 13) ---
    objects_.push_back({ 8, 705.0f, 555.0f, 0.0f, -1, "Estación Metro", "Volver a Urbania", -1, -2, 0.0f, 0.0f, 3, false });
    npcs_.push_back({ 8, 785.0f, 540.0f, 3, true, "Abuela Hattie", 12,
        { 1, 2, 0, 3, 3, 4, "Abuela Hattie" }, 50, 0.0f,
        "¡Hola cariño! Bienvenido a SimQuarter. ¡Este barrio tiene alma, música y los mejores secretos!",
        "¡Ay, qué risa me das, cielo! Nunca pierdas esa alegría.",
        "¡Qué educado! Así da gusto recibir visitas en el barrio." });

    // --- ROOM 9: Pantano del Bayou (Room 1) ---
    objects_.push_back({ 9, 560.0f, 240.0f, 0.0f, -1, "Barca de vuelta", "Volver a SimQuarter", -1, -2, 0.0f, 0.0f, 8, false });
    npcs_.push_back({ 9, 640.0f, 228.0f, 3, true, "Fantasma Pritchard", 9,
        { 0, 0, 1, 4, 2, 2, "Pritchard" }, 20, 0.0f,
        "Uuuuuh... pocos Urbz se atreven a cruzar los puentes del Bayou al anochecer...",
        "¡Jajaja! ¡Incluso un fantasma sabe apreciar un buen chiste!",
        "Gracias, mortal... quizá no te asuste esta noche." });
}

void UrbzGame::set_room(int room_idx, bool do_fade) {
    cur_room_ = std::clamp(room_idx, 0, NUM_ROOMS - 1);
    const auto& meta = ROOMS_META[cur_room_];

    // Dynamically load ONLY the current room .urmap into RAM (keeps PSP-1000 RAM super lean!)
    cur_room_data_.id = meta.id;
    cur_room_data_.name = meta.name;
    cur_room_data_.load(asset_dir_ + "/rooms/" + std::string(meta.id) + ".urmap");

    menu_open_ = false;
    dialog_open_ = false;
    using_object_ = false;
    buy_mode_ = false;
    fade_timer_ = do_fade ? 0.22f : 0.0f;

    px_ = meta.spawn_x;
    py_ = meta.spawn_y;
    p_dir_ = 4;
    facing_left_ = false;

    if (screen_ == GameScreen::PLAYING) {
        play_bgm(meta.bgm_idx);
    }

    int vw = zoom_2x_ ? (SCREEN_W / 2) : SCREEN_W;
    int vh = zoom_2x_ ? (VIEW_H / 2) : VIEW_H;
    cam_x_ = px_ - vw * 0.5f;
    cam_y_ = py_ - vh * 0.5f;
}

// ============================================================================
// Physics, Collisions & Interactions
// ============================================================================

bool UrbzGame::collides_at(float wx, float wy) const {
    int ix = static_cast<int>(wx);
    int iy = static_cast<int>(wy);
    if (!cur_room_data_.is_walkable(ix - 4, iy - 2) ||
        !cur_room_data_.is_walkable(ix + 4, iy - 2) ||
        !cur_room_data_.is_walkable(ix - 4, iy + 3) ||
        !cur_room_data_.is_walkable(ix + 4, iy + 3)) {
        return true;
    }
    for (const auto& o : objects_) {
        if (o.room_idx != cur_room_ || o.radius <= 0.0f) continue;
        float dx = wx - o.x;
        float dy = (wy - o.y) * 1.45f;
        if (dx * dx + dy * dy < o.radius * o.radius) return true;
    }
    for (const auto& n : npcs_) {
        if (n.room_idx != cur_room_) continue;
        float dx = wx - n.x;
        float dy = (wy - n.y) * 1.45f;
        if (dx * dx + dy * dy < 12.0f * 12.0f) return true;
    }
    return false;
}

void UrbzGame::update_nearest_target() {
    nearest_kind_ = 0;
    nearest_idx_ = -1;
    float best_d2 = 54.0f * 54.0f;

    for (size_t i = 0; i < objects_.size(); ++i) {
        if (objects_[i].room_idx != cur_room_) continue;
        float dx = objects_[i].x - px_;
        float dy = objects_[i].y - py_;
        float d2 = dx * dx + dy * dy;
        if (d2 < best_d2) {
            best_d2 = d2;
            nearest_kind_ = 1;
            nearest_idx_ = static_cast<int>(i);
        }
    }
    for (size_t i = 0; i < npcs_.size(); ++i) {
        if (npcs_[i].room_idx != cur_room_) continue;
        float dx = npcs_[i].x - px_;
        float dy = npcs_[i].y - py_;
        float d2 = dx * dx + dy * dy;
        if (d2 < best_d2) {
            best_d2 = d2;
            nearest_kind_ = 2;
            nearest_idx_ = static_cast<int>(i);
        }
    }
}

void UrbzGame::open_interaction_menu() {
    menu_opts_.clear();
    menu_cursor_ = 0;
    play_sfx(0);
    if (nearest_kind_ == 1 && nearest_idx_ >= 0) {
        const auto& o = objects_[nearest_idx_];
        menu_title_ = o.label;
        menu_opts_.push_back({ o.action_verb, 0 });
        if (o.desc_str_id >= 0) menu_opts_.push_back({ "Examinar", 1 });
        menu_opts_.push_back({ "Cancelar", -1 });
        menu_open_ = true;
    } else if (nearest_kind_ == 2 && nearest_idx_ >= 0) {
        menu_title_ = npcs_[nearest_idx_].name;
        menu_opts_.push_back({ "Charlar", 2 });
        menu_opts_.push_back({ "Contar chiste", 3 });
        menu_opts_.push_back({ "Halagar", 4 });
        menu_opts_.push_back({ "Cancelar", -1 });
        menu_open_ = true;
    }
}

void UrbzGame::execute_menu_option(int action_id) {
    menu_open_ = false;
    if (action_id < 0) {
        play_sfx(0);
        return;
    }
    play_sfx(1);

    if (action_id == 0 && nearest_kind_ == 1 && nearest_idx_ >= 0) {
        const auto& o = objects_[nearest_idx_];
        if (o.motive_idx == -2 && o.target_room >= 0) {
            set_room(o.target_room, true);
            return;
        }
        using_object_ = true;
        active_obj_idx_ = nearest_idx_;
        use_progress_ = 0.0f;
        use_duration_ = o.use_duration;
        vec_to_dir5(o.x - px_, o.y - py_, p_dir_, facing_left_);
    } else if (action_id == 1 && nearest_kind_ == 1 && nearest_idx_ >= 0) {
        const auto& o = objects_[nearest_idx_];
        dialog_open_ = true;
        dialog_title_ = o.label;
        dialog_portrait_ = -1;
        const std::string& raw = texts_.get(static_cast<size_t>(o.desc_str_id));
        dialog_text_ = raw.empty() ? "Un objeto auténtico de Urbania." : raw;
    } else if (nearest_kind_ == 2 && nearest_idx_ >= 0) {
        auto& npc = npcs_[nearest_idx_];
        vec_to_dir5(npc.x - px_, npc.y - py_, p_dir_, facing_left_);
        vec_to_dir5(px_ - npc.x, py_ - npc.y, npc.dir, npc.flip_x);
        play_sfx(3); // Real ROM Simlish voice clip!
        dialog_open_ = true;
        dialog_title_ = npc.name;
        dialog_portrait_ = npc.portrait_idx;
        if (action_id == 2) {
            motives_[3] = std::min(1.0f, motives_[3] + 0.22f);
            npc.relation = std::min(100, npc.relation + 5);
            dialog_text_ = npc.line_chat + " (Relación: " + std::to_string(npc.relation) + ")";
        } else if (action_id == 3) {
            motives_[3] = std::min(1.0f, motives_[3] + 0.16f);
            motives_[6] = std::min(1.0f, motives_[6] + 0.18f);
            npc.relation = std::min(100, npc.relation + 8);
            dialog_text_ = npc.line_joke + " (Relación: " + std::to_string(npc.relation) + ")";
        } else if (action_id == 4) {
            motives_[3] = std::min(1.0f, motives_[3] + 0.25f);
            npc.relation = std::min(100, npc.relation + 10);
            dialog_text_ = npc.line_compliment + " (Relación: " + std::to_string(npc.relation) + ")";
        }
        save_game();
        has_save_ = true;
    }
}

// ============================================================================
// Main Update Loop
// ============================================================================

void UrbzGame::update(float dt, const InputState& in) {
    if (dt > 0.1f) dt = 0.1f;
    ui_time_ += dt;
    if (fade_timer_ > 0.0f) fade_timer_ = std::max(0.0f, fade_timer_ - dt);
    if (toast_timer_ > 0.0f) toast_timer_ = std::max(0.0f, toast_timer_ - dt);

    // 1. TITLE SCREEN (supports Continuar / Nueva Partida when urbz_save.dat exists!)
    if (screen_ == GameScreen::TITLE) {
        if (has_save_) {
            if (in.up_pressed || in.down_pressed) {
                title_cursor_ = 1 - title_cursor_;
                play_sfx(0);
            }
            if (in.start_pressed || in.action_pressed) {
                play_sfx(1);
                if (title_cursor_ == 0 && load_game()) {
                    set_screen(GameScreen::PLAYING);
                    show_toast("¡Partida cargada!", 2.0f);
                } else {
                    set_screen(GameScreen::CREATE_A_BOD);
                }
            }
        } else {
            if (in.start_pressed || in.action_pressed) {
                play_sfx(1);
                set_screen(GameScreen::CREATE_A_BOD);
            }
        }
        return;
    }

    // 2. CREATE-A-BOD SCREEN
    if (screen_ == GameScreen::CREATE_A_BOD) {
        cab_rot_timer_ += dt;
        if (cab_rot_timer_ > 1.8f) {
            cab_rot_timer_ = 0.0f;
            static const int DIRS[8] = { 4, 3, 2, 1, 0, 1, 2, 3 };
            static const bool FLIP[8] = { false, false, false, false, false, true, true, true };
            int step = (static_cast<int>(ui_time_ / 1.8f)) % 8;
            cab_preview_dir_ = DIRS[step];
            cab_preview_flip_ = FLIP[step];
        }

        if (in.up_pressed)   { cab_cursor_ = (cab_cursor_ + 5) % 6; play_sfx(0); }
        if (in.down_pressed) { cab_cursor_ = (cab_cursor_ + 1) % 6; play_sfx(0); }
        if (cab_cursor_ < 4) {
            if (cab_cursor_ < cab_scroll_) cab_scroll_ = cab_cursor_;
            if (cab_cursor_ >= cab_scroll_ + 4) cab_scroll_ = cab_cursor_ - 3;
        } else if (cab_cursor_ == 4) {
            cab_scroll_ = 1;
        }

        int delta = (in.right_pressed ? 1 : 0) - (in.left_pressed ? 1 : 0);
        if (delta != 0) {
            play_sfx(0);
            switch (cab_cursor_) {
                case 0: player_app_.gender = (player_app_.gender + 2 + delta) % 2; break;
                case 1: player_app_.skin_tone = (player_app_.skin_tone + 4 + delta) % 4; break;
                case 2: player_app_.hair_style = (player_app_.hair_style + 4 + delta) % 4; break;
                case 3: player_app_.hair_color = (player_app_.hair_color + 6 + delta) % 6; break;
                case 4: player_app_.shirt_color = (player_app_.shirt_color + 6 + delta) % 6;
                        player_app_.pants_color = (player_app_.pants_color + 5 + delta) % 5; break;
                default: break;
            }
        }
        if (in.start_pressed || (in.action_pressed && cab_cursor_ == 5)) {
            play_sfx(1);
            populate_rooms();
            set_room(0, false);
            set_screen(GameScreen::PLAYING);
            save_game();
            has_save_ = true;
            show_toast("¡Bienvenido a Urbania!", 2.2f);
        }
        if (in.cancel_pressed) {
            play_sfx(0);
            set_screen(GameScreen::TITLE);
        }
        return;
    }

    // 3. GAMEPLAY
    if (in.select_pressed) {
        zoom_2x_ = !zoom_2x_;
        play_sfx(0);
    }

    // START = quick save game!
    if (in.start_pressed && !menu_open_ && !dialog_open_ && !buy_mode_) {
        if (save_game()) {
            has_save_ = true;
            play_sfx(1);
            show_toast("¡Partida guardada!", 2.0f);
        }
    }

    // L / R quick travel across ALL 10 real GBA rooms!
    if (!menu_open_ && !dialog_open_ && !buy_mode_ && !using_object_) {
        if (in.prev_item) { play_sfx(0); set_room((cur_room_ + NUM_ROOMS - 1) % NUM_ROOMS, true); return; }
        if (in.next_item) { play_sfx(0); set_room((cur_room_ + 1) % NUM_ROOMS, true); return; }
    }

    // In-game clock & gentle motive decay
    game_minutes_ += dt * 1.4f;
    if (game_minutes_ >= 24.0f * 60.0f) game_minutes_ -= 24.0f * 60.0f;
    const float decay[8] = { 0.0022f, 0.0014f, 0.0018f, 0.0015f, 0.0012f, 0.0024f, 0.0016f, 0.0004f };
    for (int i = 0; i < 8; ++i) motives_[i] = std::max(0.05f, motives_[i] - decay[i] * dt);

    // Dialogue overlay
    if (dialog_open_) {
        if (in.action_pressed || in.cancel_pressed) {
            dialog_open_ = false;
            play_sfx(0);
        }
        return;
    }

    // Contextual action menu
    if (menu_open_) {
        if (in.up_pressed)   { menu_cursor_ = (menu_cursor_ + static_cast<int>(menu_opts_.size()) - 1) % static_cast<int>(menu_opts_.size()); play_sfx(0); }
        if (in.down_pressed) { menu_cursor_ = (menu_cursor_ + 1) % static_cast<int>(menu_opts_.size()); play_sfx(0); }
        if (in.cancel_pressed) { menu_open_ = false; play_sfx(0); }
        if (in.action_pressed && menu_cursor_ < static_cast<int>(menu_opts_.size())) {
            execute_menu_option(menu_opts_[menu_cursor_].action_id);
        }
        return;
    }

    // Timed object interaction
    if (using_object_) {
        use_progress_ += dt / use_duration_;
        anim_timer_ += dt;
        if (use_progress_ >= 1.0f || in.cancel_pressed) {
            if (use_progress_ >= 1.0f && active_obj_idx_ >= 0 && active_obj_idx_ < static_cast<int>(objects_.size())) {
                const auto& o = objects_[active_obj_idx_];
                if (o.motive_idx >= 0 && o.motive_idx < 8) {
                    motives_[o.motive_idx] = std::min(1.0f, motives_[o.motive_idx] + o.motive_gain);
                }
                if (cur_room_ == 1) {
                    simoleons_ += 45;
                    play_sfx(2); // Real cash chime!
                    show_toast("+$45 Simoleons!", 1.8f);
                } else {
                    play_sfx(1);
                }
            }
            using_object_ = false;
            active_obj_idx_ = -1;
            use_progress_ = 0.0f;
        }
        return;
    }

    // Buy mode (Apartment & Duplex!)
    if (in.buy_toggle && (cur_room_ == 0 || cur_room_ == 7)) {
        buy_mode_ = !buy_mode_;
        play_sfx(0);
    }
    if (buy_mode_) {
        int nf = std::max(1, static_cast<int>(furn_sprites_.size()));
        if (in.prev_item || in.left_pressed)  { selected_furn_ = (selected_furn_ + nf - 1) % nf; play_sfx(0); }
        if (in.next_item || in.right_pressed) { selected_furn_ = (selected_furn_ + 1) % nf; play_sfx(0); }
        if (in.cancel_pressed) { buy_mode_ = false; play_sfx(0); }
        if (in.action_pressed && simoleons_ >= 75) {
            float drop_x = px_ + (facing_left_ ? -26.0f : 26.0f);
            float drop_y = py_ + 6.0f;
            if (cur_room_data_.is_walkable(static_cast<int>(drop_x), static_cast<int>(drop_y))) {
                simoleons_ -= 75;
                motives_[7] = std::min(1.0f, motives_[7] + 0.14f);
                objects_.push_back({ cur_room_, drop_x, drop_y, 13.0f, selected_furn_,
                                     "Mueble #" + std::to_string(selected_furn_ + 1),
                                     "Usar mueble", 42, 7, 0.25f, 1.3f, -1, true });
                play_sfx(2);
                save_game();
                has_save_ = true;
            }
        }
        return;
    }

    // Movement + solid 8x8 real GBA sliding collisions
    float mag = std::sqrt(in.move_x * in.move_x + in.move_y * in.move_y);
    float target_vx = 0.0f, target_vy = 0.0f;
    if (mag > 0.12f) {
        float nx = in.move_x / std::max(1.0f, mag);
        float ny = in.move_y / std::max(1.0f, mag);
        target_vx = nx * 86.0f;
        target_vy = ny * 54.0f;
        vec_to_dir5(nx, ny, p_dir_, facing_left_);
        moving_ = true;
    } else {
        moving_ = false;
    }

    float accel = moving_ ? 16.0f : 18.0f;
    p_vx_ += (target_vx - p_vx_) * std::min(1.0f, accel * dt);
    p_vy_ += (target_vy - p_vy_) * std::min(1.0f, accel * dt);

    float next_x = px_ + p_vx_ * dt;
    float next_y = py_ + p_vy_ * dt;
    if (!collides_at(next_x, py_)) px_ = next_x; else p_vx_ = 0.0f;
    if (!collides_at(px_, next_y)) py_ = next_y; else p_vy_ = 0.0f;

    if (moving_) {
        anim_timer_ += dt * 13.0f;
        anim_frame_ = static_cast<int>(anim_timer_) % 12;
    } else {
        anim_timer_ = 0.0f;
        anim_frame_ = 0;
    }

    for (auto& n : npcs_) {
        if (n.room_idx != cur_room_) continue;
        n.timer += dt;
        if (n.timer > 3.2f) {
            n.timer = 0.0f;
            float dx = px_ - n.x, dy = py_ - n.y;
            if (dx * dx + dy * dy < 110.0f * 110.0f) vec_to_dir5(dx, dy, n.dir, n.flip_x);
        }
    }

    update_nearest_target();
    if (in.action_pressed && nearest_kind_ != 0) open_interaction_menu();

    // Smooth camera clamped cleanly inside real room bounds
    const auto& meta = ROOMS_META[cur_room_];
    int vw = zoom_2x_ ? (SCREEN_W / 2) : SCREEN_W;
    int vh = zoom_2x_ ? (VIEW_H / 2) : VIEW_H;
    float target_cx = px_ - vw * 0.5f;
    float target_cy = (py_ - 16.0f) - vh * 0.5f;
    if (cur_room_data_.width > vw) {
        target_cx = std::clamp(target_cx, meta.min_cam_x, float(cur_room_data_.width - vw));
    } else {
        target_cx = (cur_room_data_.width - vw) * 0.5f;
    }
    if (cur_room_data_.height > vh) {
        target_cy = std::clamp(target_cy, meta.min_cam_y, float(cur_room_data_.height - vh));
    } else {
        target_cy = (cur_room_data_.height - vh) * 0.5f;
    }
    cam_x_ += (target_cx - cam_x_) * std::min(1.0f, dt * 8.0f);
    cam_y_ += (target_cy - cam_y_) * std::min(1.0f, dt * 8.0f);
}

// ============================================================================
// Drawing Primitives
// ============================================================================

void UrbzGame::draw_rect_buf(uint32_t* fb, int fbw, int fbh, int x, int y, int w, int h, uint32_t col) {
    int x0 = std::max(0, x), y0 = std::max(0, y);
    int x1 = std::min(fbw, x + w), y1 = std::min(fbh, y + h);
    for (int py = y0; py < y1; ++py) {
        uint32_t* row = fb + py * fbw;
        for (int px = x0; px < x1; ++px) row[px] = col;
    }
}

void UrbzGame::draw_rect_alpha_buf(uint32_t* fb, int fbw, int fbh, int x, int y, int w, int h, uint32_t col) {
    uint32_t a = (col >> 24) & 0xFF;
    uint32_t sr = col & 0xFF, sg = (col >> 8) & 0xFF, sb = (col >> 16) & 0xFF;
    uint32_t ia = 255 - a;
    int x0 = std::max(0, x), y0 = std::max(0, y);
    int x1 = std::min(fbw, x + w), y1 = std::min(fbh, y + h);
    for (int py = y0; py < y1; ++py) {
        uint32_t* row = fb + py * fbw;
        for (int px = x0; px < x1; ++px) {
            uint32_t d = row[px];
            uint32_t r = (sr * a + (d & 0xFF) * ia) >> 8;
            uint32_t g = (sg * a + ((d >> 8) & 0xFF) * ia) >> 8;
            uint32_t b = (sb * a + ((d >> 16) & 0xFF) * ia) >> 8;
            row[px] = 0xFF000000u | (b << 16) | (g << 8) | r;
        }
    }
}

void UrbzGame::draw_sprite_buf(uint32_t* fb, int fbw, int fbh, const Sprite& spr, int x, int y,
                               bool flip_x, int scale) {
    if (spr.pixels.empty() || scale < 1) return;
    int dx0 = x - (flip_x ? (spr.width - 1 - spr.pivot_x) : spr.pivot_x) * scale;
    int dy0 = y - spr.pivot_y * scale;
    for (int sy = 0; sy < spr.height; ++sy) {
        const uint32_t* srow = spr.pixels.data() + sy * spr.width;
        for (int sx = 0; sx < spr.width; ++sx) {
            uint32_t c = srow[flip_x ? (spr.width - 1 - sx) : sx];
            if ((c >> 24) < 128) continue;
            for (int oy = 0; oy < scale; ++oy) {
                int py = dy0 + sy * scale + oy;
                if (py < 0 || py >= fbh) continue;
                for (int ox = 0; ox < scale; ++ox) {
                    int px = dx0 + sx * scale + ox;
                    if (px >= 0 && px < fbw) fb[py * fbw + px] = c;
                }
            }
        }
    }
}

void UrbzGame::draw_indexed_buf(uint32_t* fb, int fbw, int fbh, const IndexedSprite& spr,
                                const std::array<uint32_t, 16>& pal,
                                int x, int y, bool flip_x, int scale) {
    if (spr.indices.empty() || scale < 1) return;
    int dx0 = x - (flip_x ? (spr.width - 1 - spr.pivot_x) : spr.pivot_x) * scale;
    int dy0 = y - spr.pivot_y * scale;
    for (int sy = 0; sy < spr.height; ++sy) {
        const uint8_t* srow = spr.indices.data() + sy * spr.width;
        for (int sx = 0; sx < spr.width; ++sx) {
            uint8_t idx = srow[flip_x ? (spr.width - 1 - sx) : sx];
            if (idx == 0) continue;
            uint32_t c = pal[idx & 15];
            for (int oy = 0; oy < scale; ++oy) {
                int py = dy0 + sy * scale + oy;
                if (py < 0 || py >= fbh) continue;
                for (int ox = 0; ox < scale; ++ox) {
                    int px = dx0 + sx * scale + ox;
                    if (px >= 0 && px < fbw) fb[py * fbw + px] = c;
                }
            }
        }
    }
}

void UrbzGame::draw_urb_buf(uint32_t* fb, int fbw, int fbh, const UrbAppearance& app, int dir, bool flip_x,
                            int anim_mode, int frame, int sx, int sy, int scale) {
    const auto& gs = genders_[std::clamp(app.gender, 0, 1)];
    int h = std::clamp(app.hair_style, 0, 3);
    int d = std::clamp(dir, 0, 4);

    std::array<uint32_t, 16> body_pal, head_pal;
    build_character_palettes(app, body_pal, head_pal);

    int sw = 7 * scale, sh = 3 * scale;
    for (int dy = -sh; dy <= sh; ++dy) {
        int py = sy + dy;
        if (py < 0 || py >= fbh) continue;
        float t = float(dy) / float(std::max(1, sh));
        int hw = static_cast<int>(sw * std::sqrt(std::max(0.0f, 1.0f - t * t)));
        for (int dx = -hw; dx <= hw; ++dx) {
            int px = sx + dx;
            if (px < 0 || px >= fbw) continue;
            uint32_t bg = fb[py * fbw + px];
            uint32_t r = ((bg & 0xFF) * 140) >> 8;
            uint32_t g = (((bg >> 8) & 0xFF) * 140) >> 8;
            uint32_t b = (((bg >> 16) & 0xFF) * 140) >> 8;
            fb[py * fbw + px] = 0xFF000000u | (b << 16) | (g << 8) | r;
        }
    }

    const IndexedSprite* body = &gs.body_idle[d];
    const IndexedSprite* head = &gs.head_idle[h][d];
    if (anim_mode == 1 && !gs.body_walk[d].empty()) {
        int f = frame % static_cast<int>(gs.body_walk[d].size());
        body = &gs.body_walk[d][f];
        if (!gs.head_walk[h][d].empty()) head = &gs.head_walk[h][d][f % static_cast<int>(gs.head_walk[h][d].size())];
    } else if (anim_mode == 2 && !gs.body_act.empty()) {
        body = &gs.body_act[0];
        if (!gs.head_act[h].empty()) head = &gs.head_act[h][0];
    }

    draw_indexed_buf(fb, fbw, fbh, *body, body_pal, sx, sy, flip_x, scale);
    draw_indexed_buf(fb, fbw, fbh, *head, head_pal, sx, sy, flip_x, scale);
}

void UrbzGame::draw_gba_text(uint32_t* fb, int fbw, int fbh, const GbaFont& font,
                             int x, int y, const std::string& utf8, uint32_t fg_abgr,
                             int scale, int max_w) {
    if (font.widths.empty() || scale < 1) return;
    auto codes = utf8_to_gba_codes(utf8);
    int cx = x, cy = y;
    const uint32_t shadow_col = abgr(20, 10, 32);

    for (size_t i = 0; i < codes.size(); ++i) {
        uint8_t code = codes[i];
        if (code == '\n') {
            cx = x;
            cy += (font.height + 2) * scale;
            continue;
        }
        if (code < font.first || code > font.last) continue;
        int ci = code - font.first;
        int gw = font.widths[ci];

        if (max_w > 0 && code == ' ') {
            int next_w = 0;
            for (size_t j = i + 1; j < codes.size() && codes[j] != ' ' && codes[j] != '\n'; ++j) {
                if (codes[j] >= font.first && codes[j] <= font.last)
                    next_w += font.widths[codes[j] - font.first] * scale;
            }
            if (cx + gw * scale + next_w > x + max_w) {
                cx = x;
                cy += (font.height + 2) * scale;
                continue;
            }
        }

        uint16_t goff = font.offsets[ci];
        int nib = 0;
        for (int gx = 0; gx < gw; ++gx) {
            for (int gy = 0; gy < font.height; ++gy) {
                size_t bi = size_t(goff) + size_t(nib >> 1);
                uint8_t val = 0;
                if (bi < font.data.size()) val = (nib & 1) ? (font.data[bi] >> 4) : (font.data[bi] & 0xF);
                ++nib;
                if (val == 0) continue;
                uint32_t col = (val == 2) ? shadow_col : fg_abgr;
                for (int oy = 0; oy < scale; ++oy) {
                    int py = cy + gy * scale + oy;
                    if (py < 0 || py >= fbh) continue;
                    for (int ox = 0; ox < scale; ++ox) {
                        int px = cx + gx * scale + ox;
                        if (px >= 0 && px < fbw) fb[py * fbw + px] = col;
                    }
                }
            }
        }
        cx += gw * scale;
    }
}

void UrbzGame::draw_yellow_arrow_buf(uint32_t* fb, int fbw, int fbh, int cx, int cy, int scale) {
    for (int dy = 0; dy < 7; ++dy) {
        draw_rect_buf(fb, fbw, fbh, cx - 3 * scale, cy + dy * scale, 7 * scale, scale, abgr(110, 62, 10));
        draw_rect_buf(fb, fbw, fbh, cx - 2 * scale, cy + dy * scale, 5 * scale, scale,
                      dy < 3 ? abgr(255, 232, 64) : abgr(240, 184, 24));
    }
    for (int dy = 0; dy < 7; ++dy) {
        int hw = 6 - dy;
        draw_rect_buf(fb, fbw, fbh, cx - (hw + 1) * scale, cy + (7 + dy) * scale, (hw * 2 + 3) * scale, scale, abgr(110, 62, 10));
        if (hw > 0) {
            draw_rect_buf(fb, fbw, fbh, cx - hw * scale, cy + (7 + dy) * scale, (hw * 2 + 1) * scale, scale,
                          dy < 3 ? abgr(255, 224, 48) : abgr(232, 152, 16));
        }
    }
}

// ============================================================================
// Screen 1: Real ROM Title Screen
// ============================================================================

void UrbzGame::render_title(uint32_t* fb) {
    std::fill(gba_fb_.begin(), gba_fb_.end(), 0xFF000000u);
    draw_sprite_buf(gba_fb_.data(), GBA_W, GBA_H, ui_title_bg_, 0, 0);

    int st_fr = static_cast<int>(ui_time_ * 12.0f) % 5;
    draw_sprite_buf(gba_fb_.data(), GBA_W, GBA_H, ui_title_static_[st_fr], 8, 8);
    draw_sprite_buf(gba_fb_.data(), GBA_W, GBA_H, ui_title_logo_es_, 8, 8);

    if (has_save_) {
        // Show "Continuar" / "Nueva Partida" inside lower black billboard!
        std::string s0 = (title_cursor_ == 0) ? "> Continuar" : "  Continuar";
        std::string s1 = (title_cursor_ == 1) ? "> Nueva Partida" : "  Nueva Partida";
        draw_gba_text(gba_fb_.data(), GBA_W, GBA_H, font_hud_, 18, 75, s0,
                      title_cursor_ == 0 ? abgr(255, 232, 92) : abgr(220, 216, 235), 1);
        draw_gba_text(gba_fb_.data(), GBA_W, GBA_H, font_hud_, 18, 86, s1,
                      title_cursor_ == 1 ? abgr(255, 232, 92) : abgr(220, 216, 235), 1);
    } else if (std::fmod(ui_time_, 0.95f) < 0.62f) {
        std::string prompt = "Pulsa START";
        int pw = font_ui_.measure(prompt, 1);
        draw_gba_text(gba_fb_.data(), GBA_W, GBA_H, font_ui_, 60 - pw / 2, 79, prompt, abgr(248, 226, 92), 1);
    }

    for (int sy = 0; sy < SCREEN_H / 2; ++sy) {
        const uint32_t* src = gba_fb_.data() + sy * GBA_W;
        uint32_t* dst0 = fb + (sy * 2) * SCREEN_W;
        uint32_t* dst1 = fb + (sy * 2 + 1) * SCREEN_W;
        for (int sx = 0; sx < GBA_W; ++sx) {
            uint32_t c = src[sx];
            dst0[sx * 2] = dst0[sx * 2 + 1] = c;
            dst1[sx * 2] = dst1[sx * 2 + 1] = c;
        }
    }

    std::string copy = "(c) 2004 Electronic Arts Inc. - Port PSP";
    int cw = font_hud_.measure(copy, 1);
    draw_gba_text(fb, SCREEN_W, SCREEN_H, font_hud_, (SCREEN_W - cw) / 2, 256, copy, abgr(236, 232, 248), 1);
}

// ============================================================================
// Screen 2: Real ROM Create-a-Bod
// ============================================================================

void UrbzGame::render_create_a_bod(uint32_t* fb) {
    int scroll = static_cast<int>(ui_time_ * 16.0f);

    if (!ui_create_bg_tile_.pixels.empty()) {
        int tw = ui_create_bg_tile_.width, th = ui_create_bg_tile_.height;
        for (int y = 0; y < SCREEN_H; ++y) {
            int sy = ((y + scroll) % th + th) % th;
            const uint32_t* srow = ui_create_bg_tile_.pixels.data() + sy * tw;
            uint32_t* drow = fb + y * SCREEN_W;
            for (int x = 0; x < SCREEN_W; ++x) drow[x] = srow[((x + scroll) % tw + tw) % tw];
        }
        for (int y = 0; y < GBA_H; ++y) {
            int sy = ((y + scroll / 2) % th + th) % th;
            const uint32_t* srow = ui_create_bg_tile_.pixels.data() + sy * tw;
            uint32_t* drow = gba_fb_.data() + y * GBA_W;
            for (int x = 0; x < GBA_W; ++x) drow[x] = srow[((x + scroll / 2) % tw + tw) % tw];
        }
    }

    draw_urb_buf(gba_fb_.data(), GBA_W, GBA_H, player_app_, cab_preview_dir_, cab_preview_flip_,
                 0, 0, 183, 134, 2);
    draw_sprite_buf(gba_fb_.data(), GBA_W, GBA_H, ui_create_frame_, 0, 0);

    std::string hdr = "Crear-un-Urb";
    draw_gba_text(gba_fb_.data(), GBA_W, GBA_H, font_ui_, 63 - font_ui_.measure(hdr) / 2, 9, hdr, abgr(255, 255, 255));
    draw_gba_text(gba_fb_.data(), GBA_W, GBA_H, font_ui_, 180 - font_ui_.measure(player_app_.name) / 2, 9, player_app_.name, abgr(255, 255, 255));

    static const char* GENDER_N[2] = { "Chico", "Chica" };
    static const char* SKIN_N[4]   = { "Clara", "Media", "Canela", "Oscura" };
    static const char* HAIR_N[4]   = { "Clásico", "Rapado", "Urbano", "Largo" };
    static const char* HCOL_N[6]   = { "Castaño", "Rubio", "Pelirrojo", "Negro", "Azul", "Rosa" };
    static const char* OUTFIT_N[6] = { "Verde", "Rojo", "Azul", "Morado", "Naranja", "Blanco" };

    std::string labels[5] = {
        std::string("Género: ") + GENDER_N[player_app_.gender],
        std::string("Piel: ")   + SKIN_N[player_app_.skin_tone],
        std::string("Pelo: ")   + HAIR_N[player_app_.hair_style],
        std::string("Color: ")  + HCOL_N[player_app_.hair_color],
        std::string("Ropa: ")   + OUTFIT_N[player_app_.shirt_color],
    };

    for (int slot = 0; slot < 4; ++slot) {
        int opt_i = cab_scroll_ + slot;
        if (opt_i < 0 || opt_i >= 5) continue;
        int by = 43 + slot * 24;
        bool active = (cab_cursor_ == opt_i);
        if (active) draw_sprite_buf(gba_fb_.data(), GBA_W, GBA_H, ui_create_sel_bar_, 8, by - 1);
        int tw = font_ui_.measure(labels[opt_i]);
        draw_gba_text(gba_fb_.data(), GBA_W, GBA_H, font_ui_, 64 - tw / 2, by + 2, labels[opt_i],
                      active ? abgr(255, 248, 128) : abgr(255, 255, 255));
    }

    draw_sprite_buf(gba_fb_.data(), GBA_W, GBA_H, ui_btn_a_, 14, 137);
    bool ok_active = (cab_cursor_ == 5);
    if (ok_active) draw_rect_buf(gba_fb_.data(), GBA_W, GBA_H, 34, 138, 34, 14, abgr(168, 44, 255));
    draw_gba_text(gba_fb_.data(), GBA_W, GBA_H, font_ui_, 38, 140, "OK",
                  ok_active ? abgr(255, 248, 128) : abgr(255, 255, 255));

    constexpr int DST_W = 408;
    constexpr int DST_X = (SCREEN_W - DST_W) / 2;
    for (int dy = 0; dy < SCREEN_H; ++dy) {
        int sy = (dy * GBA_H) / SCREEN_H;
        const uint32_t* srow = gba_fb_.data() + sy * GBA_W;
        uint32_t* drow = fb + dy * SCREEN_W + DST_X;
        for (int dx = 0; dx < DST_W; ++dx) drow[dx] = srow[(dx * GBA_W) / DST_W];
    }
}

// ============================================================================
// Screen 3: Real GBA Rooms + Real 3D Portrait Dialogue + Real Purple HUD
// ============================================================================

void UrbzGame::render_world(uint32_t* fb) {
    const int scale = zoom_2x_ ? 2 : 1;
    const int cx0 = static_cast<int>(cam_x_);
    const int cy0 = static_cast<int>(cam_y_);

    // 1. Real Room Background (Layer 0 + Layer 1)
    for (int sy = 0; sy < VIEW_H; ++sy) {
        int wy = cy0 + sy / scale;
        uint32_t* drow = fb + sy * SCREEN_W;
        if (wy < 0 || wy >= cur_room_data_.height) {
            std::fill(drow, drow + SCREEN_W, 0xFF000000u);
            continue;
        }
        const uint16_t* srow = cur_room_data_.bg16.data() + size_t(wy) * size_t(cur_room_data_.width);
        for (int sx = 0; sx < SCREEN_W; ++sx) {
            int wx = cx0 + sx / scale;
            drow[sx] = (wx < 0 || wx >= cur_room_data_.width) ? 0xFF000000u : expand_abgr1555(srow[wx]);
        }
    }

    // 2. Depth-sorted entities
    struct DrawItem { float y; int kind; int idx; };
    std::vector<DrawItem> list;
    list.push_back({ py_, 1, 0 });
    for (size_t i = 0; i < objects_.size(); ++i) {
        if (objects_[i].room_idx == cur_room_ && objects_[i].furn_id >= 0) list.push_back({ objects_[i].y, 0, int(i) });
    }
    for (size_t i = 0; i < npcs_.size(); ++i) {
        if (npcs_[i].room_idx == cur_room_) list.push_back({ npcs_[i].y, 2, int(i) });
    }
    std::sort(list.begin(), list.end(), [](const DrawItem& a, const DrawItem& b) { return a.y < b.y; });

    for (const auto& it : list) {
        if (it.kind == 0) {
            const auto& o = objects_[it.idx];
            draw_sprite_buf(fb, SCREEN_W, VIEW_H, furn_sprites_[o.furn_id],
                            (int(o.x) - cx0) * scale, (int(o.y) - cy0) * scale, false, scale);
        } else if (it.kind == 1) {
            int amode = using_object_ ? 2 : (moving_ ? 1 : 0);
            draw_urb_buf(fb, SCREEN_W, VIEW_H, player_app_, p_dir_, facing_left_,
                         amode, anim_frame_, (int(px_) - cx0) * scale, (int(py_) - cy0) * scale, scale);
        } else {
            const auto& n = npcs_[it.idx];
            draw_urb_buf(fb, SCREEN_W, VIEW_H, n.app, n.dir, n.flip_x,
                         0, 0, (int(n.x) - cx0) * scale, (int(n.y) - cy0) * scale, scale);
        }
    }

    // 3. Real Room Foreground Overlay (Layer 2: handrails, lampposts, walls in front of Urb!)
    for (int sy = 0; sy < VIEW_H; ++sy) {
        int wy = cy0 + sy / scale;
        if (wy < 0 || wy >= cur_room_data_.height) continue;
        const uint16_t* frow = cur_room_data_.fg16.data() + size_t(wy) * size_t(cur_room_data_.width);
        uint32_t* drow = fb + sy * SCREEN_W;
        for (int sx = 0; sx < SCREEN_W; ++sx) {
            int wx = cx0 + sx / scale;
            if (wx < 0 || wx >= cur_room_data_.width) continue;
            uint16_t c = frow[wx];
            if (c & 0x8000u) drow[sx] = expand_abgr1555(c);
        }
    }

    // 4. Real spinning green Plumbob & '!' speech bubbles
    {
        int sx = (int(px_) - cx0) * scale;
        int sy = (int(py_) - cy0 - 54) * scale + int(std::sin(ui_time_ * 4.5f) * 2.0f * scale);
        draw_sprite_buf(fb, SCREEN_W, VIEW_H, ui_plumbob_[int(ui_time_ * 8.0f) % 8], sx, sy, false, scale);
    }
    for (const auto& n : npcs_) {
        if (n.room_idx != cur_room_) continue;
        int sx = (int(n.x) - cx0) * scale;
        int sy = (int(n.y) - cy0 - 44) * scale + int(std::sin(ui_time_ * 4.0f) * 2.0f * scale);
        draw_sprite_buf(fb, SCREEN_W, VIEW_H, ui_bubble_excl_, sx, sy, false, scale);
    }

    // 5. Golden interaction arrow
    if (!menu_open_ && !dialog_open_ && !using_object_ && !buy_mode_ && nearest_kind_ != 0) {
        float tx = (nearest_kind_ == 1) ? objects_[nearest_idx_].x : npcs_[nearest_idx_].x;
        float ty = (nearest_kind_ == 1) ? objects_[nearest_idx_].y : npcs_[nearest_idx_].y;
        int bob = int(std::sin(ui_time_ * 7.5f) * 3.0f * scale);
        draw_yellow_arrow_buf(fb, SCREEN_W, VIEW_H, (int(tx) - cx0) * scale, (int(ty) - cy0 - 38) * scale + bob, scale);
    }

    // 6. Vertical blue progress bar during timed interactions
    if (using_object_) {
        int px_s = (int(px_) - cx0) * scale + 14 * scale;
        int py_s = (int(py_) - cy0 - 36) * scale;
        int bw = 8 * scale, bh = 32 * scale;
        draw_rect_buf(fb, SCREEN_W, VIEW_H, px_s, py_s, bw, bh, abgr(20, 14, 34));
        draw_rect_buf(fb, SCREEN_W, VIEW_H, px_s + scale, py_s + scale, bw - 2 * scale, bh - 2 * scale, abgr(236, 236, 244));
        draw_rect_buf(fb, SCREEN_W, VIEW_H, px_s + 2 * scale, py_s + 2 * scale, bw - 4 * scale, bh - 4 * scale, abgr(42, 46, 68));
        int fill_h = int((bh - 4 * scale) * std::clamp(use_progress_, 0.0f, 1.0f));
        if (fill_h > 0) draw_rect_buf(fb, SCREEN_W, VIEW_H, px_s + 2 * scale, py_s + bh - 2 * scale - fill_h, bw - 4 * scale, fill_h, abgr(44, 152, 248));
    }

    // 7. Top room pill + quick controls hint
    if (!dialog_open_) {
        char rbuf[64];
        std::snprintf(rbuf, sizeof(rbuf), "%d/%d %s", cur_room_ + 1, NUM_ROOMS, cur_room_data_.name.c_str());
        int rw = font_hud_.measure(rbuf, 1);
        draw_rect_alpha_buf(fb, SCREEN_W, VIEW_H, 6, 5, rw + 12, 16, abgr(32, 14, 52, 195));
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, 12, 8, rbuf, abgr(255, 255, 255), 1);

        std::string hint = "[L/R] Zonas  [START] Guardar";
        int hw = font_hud_.measure(hint, 1);
        draw_rect_alpha_buf(fb, SCREEN_W, VIEW_H, SCREEN_W - hw - 14, 5, hw + 10, 16, abgr(32, 14, 52, 195));
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, SCREEN_W - hw - 9, 8, hint, abgr(224, 200, 255), 1);
    }

    // 8. Toast notification banner
    if (toast_timer_ > 0.0f) {
        int tw = font_ui_.measure(toast_text_, 1);
        int tx = (SCREEN_W - tw) / 2;
        draw_rect_alpha_buf(fb, SCREEN_W, VIEW_H, tx - 10, 26, tw + 20, 18, abgr(52, 18, 86, 230));
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_ui_, tx, 30, toast_text_, abgr(255, 240, 104), 1);
    }

    // 9. Contextual Action Menu
    if (menu_open_) {
        int mw = 186;
        int mh = 26 + int(menu_opts_.size()) * 20;
        int mx = (SCREEN_W - mw) / 2;
        int my = (VIEW_H - mh) / 2;
        draw_rect_buf(fb, SCREEN_W, VIEW_H, mx - 2, my - 2, mw + 4, mh + 4, abgr(34, 12, 54));
        draw_rect_buf(fb, SCREEN_W, VIEW_H, mx, my, mw, mh, abgr(148, 88, 194));
        draw_rect_buf(fb, SCREEN_W, VIEW_H, mx + 2, my + 2, mw - 4, 18, abgr(74, 30, 106));
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_ui_, mx + 8, my + 6, menu_title_, abgr(255, 232, 104), 1);

        for (size_t i = 0; i < menu_opts_.size(); ++i) {
            int oy = my + 24 + int(i) * 20;
            bool sel = (int(i) == menu_cursor_);
            draw_rect_buf(fb, SCREEN_W, VIEW_H, mx + 4, oy, mw - 8, 17, sel ? abgr(168, 44, 255) : abgr(64, 22, 98));
            draw_gba_text(fb, SCREEN_W, VIEW_H, font_ui_, mx + 12, oy + 3, menu_opts_[i].label,
                          sel ? abgr(255, 248, 128) : abgr(255, 255, 255), 1);
        }
    }

    // 10. REAL GBA DIALOGUE BOX WITH REAL 3D-RENDERED NPC PORTRAIT!
    if (dialog_open_) {
        // Draw real 3D-rendered GBA portrait (112x104) floating cleanly directly above the dialogue box (just like real GBA!)
        if (dialog_portrait_ >= 0 && dialog_portrait_ < 20 && !portraits_[dialog_portrait_].pixels.empty()) {
            const Sprite& pr = portraits_[dialog_portrait_];
            int px_p = SCREEN_W - pr.width - 14;
            int py_p = VIEW_H - 76 - pr.height + 8;
            draw_sprite_buf(fb, SCREEN_W, VIEW_H, pr, px_p, py_p, false, 1);
        }

        // Authentic purple GBA dialogue box + top speaker nameplate
        int bx = 12, by = VIEW_H - 78, bw = SCREEN_W - 24, bh = 72;
        // Speaker nameplate tab
        int nw = std::max(112, font_ui_.measure(dialog_title_, 1) + 20);
        draw_rect_buf(fb, SCREEN_W, VIEW_H, bx - 2, by - 20, nw + 4, 22, abgr(34, 12, 54));
        draw_rect_buf(fb, SCREEN_W, VIEW_H, bx, by - 18, nw, 20, abgr(166, 108, 212));
        draw_rect_buf(fb, SCREEN_W, VIEW_H, bx + 3, by - 15, nw - 6, 15, abgr(74, 26, 112));
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_ui_, bx + 10, by - 12, dialog_title_, abgr(255, 236, 108), 1);

        // Main dialogue box
        draw_rect_buf(fb, SCREEN_W, VIEW_H, bx - 2, by - 2, bw + 4, bh + 4, abgr(34, 12, 54));
        draw_rect_buf(fb, SCREEN_W, VIEW_H, bx, by, bw, bh, abgr(166, 108, 212));
        draw_rect_buf(fb, SCREEN_W, VIEW_H, bx + 4, by + 4, bw - 8, bh - 8, abgr(62, 20, 96));
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_ui_, bx + 12, by + 11, dialog_text_, abgr(255, 255, 255), 1, bw - 38);
        if (std::fmod(ui_time_, 0.8f) < 0.5f) {
            draw_sprite_buf(fb, SCREEN_W, VIEW_H, ui_btn_a_, bx + bw - 24, by + bh - 22, false, 1);
        }
    }

    // 11. Buy Mode Overlay
    if (buy_mode_) {
        int bx = SCREEN_W - 188, by = 26, bw = 180, bh = 112;
        draw_rect_buf(fb, SCREEN_W, VIEW_H, bx - 2, by - 2, bw + 4, bh + 4, abgr(34, 12, 54));
        draw_rect_buf(fb, SCREEN_W, VIEW_H, bx, by, bw, bh, abgr(148, 88, 194));
        draw_rect_buf(fb, SCREEN_W, VIEW_H, bx + 4, by + 4, bw - 8, 18, abgr(64, 22, 98));
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_ui_, bx + 10, by + 8, "Modo Compra ($75)", abgr(255, 232, 104), 1);
        draw_rect_buf(fb, SCREEN_W, VIEW_H, bx + 10, by + 28, 72, 62, abgr(48, 16, 76));
        if (selected_furn_ >= 0 && selected_furn_ < int(furn_sprites_.size())) {
            draw_sprite_buf(fb, SCREEN_W, VIEW_H, furn_sprites_[selected_furn_], bx + 46, by + 76, false, 1);
        }
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, bx + 90, by + 34, "Objeto #" + std::to_string(selected_furn_ + 1), abgr(255, 255, 255), 1);
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, bx + 90, by + 50, "[L/R] Cambiar", abgr(220, 200, 255), 1);
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, bx + 90, by + 64, "[X/Esp] Poner", abgr(120, 255, 130), 1);
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, bx + 90, by + 78, "[B/Esc] Salir", abgr(255, 180, 180), 1);
    }

    if (fade_timer_ > 0.0f) {
        uint8_t a = static_cast<uint8_t>(std::min(255.0f, (fade_timer_ / 0.22f) * 255.0f));
        draw_rect_alpha_buf(fb, SCREEN_W, VIEW_H, 0, 0, SCREEN_W, VIEW_H, abgr(12, 6, 20, a));
    }

    render_purple_hud(fb);
}

void UrbzGame::render_purple_hud(uint32_t* fb) {
    const int hy = VIEW_H;
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, 0, hy, SCREEN_W, HUD_H, abgr(58, 18, 92));

    for (int i = 0; i < 8; ++i) {
        int cx = 96 + i * 48;
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, cx + 2, hy + 46, 44, 16, abgr(132, 74, 174));
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, cx + 4, hy + 60, 40, 2,  abgr(212, 164, 244));
        int bx = cx + 6, by = hy + 50, bw = 36, bh = 8;
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, bx - 2, by - 2, bw + 4, bh + 4, abgr(38, 12, 62));
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, bx, by, bw, bh, abgr(212, 24, 34));
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, bx, by, bw, 2,  abgr(248, 88, 96));
        int gw = static_cast<int>(bw * std::clamp(motives_[i], 0.0f, 1.0f));
        if (gw > 0) {
            draw_rect_buf(fb, SCREEN_W, SCREEN_H, bx, by, gw, bh, abgr(34, 218, 46));
            draw_rect_buf(fb, SCREEN_W, SCREEN_H, bx, by, gw, 2,  abgr(138, 255, 148));
        }
    }

    draw_sprite_buf(fb, SCREEN_W, SCREEN_H, ui_hud_bottom_, 0, hy, false, 2);

    int total_m = static_cast<int>(game_minutes_);
    int hr24 = (total_m / 60) % 24;
    int mn = total_m % 60;
    bool pm = hr24 >= 12;
    int hr12 = hr24 % 12;
    if (hr12 == 0) hr12 = 12;
    char tbuf[32];
    std::snprintf(tbuf, sizeof(tbuf), "%d:%02d %s", hr12, mn, pm ? "pm" : "am");
    draw_gba_text(fb, SCREEN_W, SCREEN_H, font_hud_, 48 - font_hud_.measure(tbuf, 2) / 2, hy + 8, tbuf, abgr(255, 255, 255), 2);

    char sbuf[32];
    if (simoleons_ >= 1000) std::snprintf(sbuf, sizeof(sbuf), "$%d,%03d", simoleons_ / 1000, simoleons_ % 1000);
    else std::snprintf(sbuf, sizeof(sbuf), "$%d", simoleons_);
    draw_gba_text(fb, SCREEN_W, SCREEN_H, font_hud_, 48 - font_hud_.measure(sbuf, 2) / 2, hy + 38, sbuf, abgr(255, 255, 255), 2);
}

void UrbzGame::render(uint32_t* framebuffer) {
    switch (screen_) {
        case GameScreen::TITLE:        render_title(framebuffer); break;
        case GameScreen::CREATE_A_BOD: render_create_a_bod(framebuffer); break;
        case GameScreen::PLAYING:      render_world(framebuffer); break;
    }
}
