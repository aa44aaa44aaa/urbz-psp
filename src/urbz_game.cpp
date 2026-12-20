#include "urbz_game.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unordered_map>

static constexpr int GBA_W = 240;
static constexpr int GBA_H = 160;
static constexpr int HUD_H = 64;                // Real 240x32 ROM HUD at 2x integer scale = 480x64
static constexpr int VIEW_H = SCREEN_H - HUD_H; // 208px gameplay viewport

static inline uint32_t abgr(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    return (uint32_t(a) << 24) | (uint32_t(b) << 16) | (uint32_t(g) << 8) | uint32_t(r);
}

// Precomputed 32768-entry ABGR1555 -> ABGR8888 LUT (1 load instead of 9 bit-ops per pixel on PSP MIPS!)
static uint32_t g_lut5551[32768];
static bool g_lut_ready = false;

static void init_lut5551() {
    if (g_lut_ready) return;
    for (uint32_t c = 0; c < 32768; ++c) {
        uint32_t r = (c & 0x1Fu);        r = (r << 3) | (r >> 2);
        uint32_t g = ((c >> 5) & 0x1Fu); g = (g << 3) | (g >> 2);
        uint32_t b = ((c >> 10) & 0x1Fu); b = (b << 3) | (b >> 2);
        g_lut5551[c] = 0xFF000000u | (b << 16) | (g << 8) | r;
    }
    g_lut_ready = true;
}

static inline uint32_t expand_abgr1555(uint16_t c) {
    return g_lut5551[c & 0x7FFFu];
}

// Single-file sequential UPAK reader (eliminates 835 FAT32 fopen() seeks on PSP Memory Stick!)
struct UpakArchive {
    struct Entry { uint32_t off, size; };
    std::vector<uint8_t> blob;
    std::unordered_map<std::string, Entry> index;

    bool load(const std::string& path) {
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return false;
        std::fseek(f, 0, SEEK_END);
        long sz = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        if (sz < 8) { std::fclose(f); return false; }
        blob.resize(static_cast<size_t>(sz));
        size_t got = std::fread(blob.data(), 1, blob.size(), f);
        std::fclose(f);
        if (got != blob.size() || std::memcmp(blob.data(), "UPAK", 4) != 0) {
            blob.clear();
            return false;
        }
        uint32_t count = 0;
        std::memcpy(&count, blob.data() + 4, 4);
        if (8u + size_t(count) * 64u > blob.size()) { blob.clear(); return false; }
        index.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t* e = blob.data() + 8 + size_t(i) * 64;
            char name[57];
            std::memcpy(name, e, 56);
            name[56] = '\0';
            uint32_t off = 0, len = 0;
            std::memcpy(&off, e + 56, 4);
            std::memcpy(&len, e + 60, 4);
            if (size_t(off) + size_t(len) <= blob.size()) {
                index[name] = { off, len };
            }
        }
        return !index.empty();
    }

    const uint8_t* find(const std::string& rel, size_t& out_len) const {
        auto it = index.find(rel);
        if (it == index.end()) return nullptr;
        out_len = it->second.size;
        return blob.data() + it->second.off;
    }
};

// 10 iconic real GBA rooms extracted from master room table 0x073568
const UrbzGame::RoomMeta UrbzGame::ROOMS_META[NUM_ROOMS] = {
    { "room_19_apt",     "Ático Incompleto",         2, 285.0f, 270.0f,  0.0f,  0.0f },
    { "room_45_lobby",   "Torre del Rey - Vestíbulo",0, 195.0f, 355.0f,  0.0f,  0.0f },
    { "room_00_rooftop", "Torre del Rey - Azotea",   0, 232.0f, 318.0f,  0.0f,  0.0f },
    { "room_16_urbania", "Plaza de Miniópolis",      1, 620.0f, 680.0f, 96.0f, 96.0f },
    { "room_18_office",  "Despacho de Millonetis",   0, 324.0f, 244.0f,  0.0f,  0.0f },
    { "room_38_jail",    "Comisaría y Cárcel",       2, 468.0f, 228.0f,  0.0f,  0.0f },
    { "room_24_club",    "Club Xizzle / Urbania",    1, 356.0f, 244.0f,  0.0f,  0.0f },
    { "room_20_duplex",  "Piso Dúplex",              2, 476.0f, 372.0f,  0.0f,  0.0f },
    { "room_13_simq",    "Barriada Sim - Glasstown", 1, 748.0f, 548.0f, 64.0f, 64.0f },
    { "room_01_bayou",   "Pantano del Bayou",        2, 604.0f, 236.0f,  0.0f,  0.0f },
};

const char* UrbzGame::rep_group_name(int g) {
    static const char* NAMES[4] = { "Macarras", "Empollones", "Bohemios", "Ricachones" };
    return NAMES[std::clamp<int>(g, 0, 3)];
}

std::string UrbzGame::format_rom_str(size_t idx) const {
    std::string s = texts_.get(idx);
    auto replace_all = [](std::string& str, const std::string& from, const std::string& to) {
        size_t pos = 0;
        while ((pos = str.find(from, pos)) != std::string::npos) {
            str.replace(pos, from.size(), to);
            pos += to.size();
        }
    };
    replace_all(s, "@1", player_app_.name);
    replace_all(s, "@3", rep_group_name(player_app_.rep_group));
    return s;
}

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

bool load_utex_mem(const uint8_t* ptr, size_t len, Sprite& out) {
    if (!ptr || len < 12 || std::memcmp(ptr, "UTEX", 4) != 0) return false;
    uint16_t w = 0, h = 0;
    int16_t px = 0, py = 0;
    std::memcpy(&w, ptr + 4, 2);
    std::memcpy(&h, ptr + 6, 2);
    std::memcpy(&px, ptr + 8, 2);
    std::memcpy(&py, ptr + 10, 2);
    size_t nbytes = size_t(w) * size_t(h) * 4;
    if (12 + nbytes > len) return false;
    out.width = w;
    out.height = h;
    out.pivot_x = px;
    out.pivot_y = py;
    out.pixels.resize(size_t(w) * size_t(h));
    std::memcpy(out.pixels.data(), ptr + 12, nbytes);
    return true;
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

bool load_u8tx_mem(const uint8_t* ptr, size_t len, IndexedSprite& out) {
    if (!ptr || len < 12 || std::memcmp(ptr, "U8TX", 4) != 0) return false;
    uint16_t w = 0, h = 0;
    int16_t px = 0, py = 0;
    std::memcpy(&w, ptr + 4, 2);
    std::memcpy(&h, ptr + 6, 2);
    std::memcpy(&px, ptr + 8, 2);
    std::memcpy(&py, ptr + 10, 2);
    size_t nbytes = size_t(w) * size_t(h);
    if (12 + nbytes > len) return false;
    out.width = w;
    out.height = h;
    out.pivot_x = px;
    out.pivot_y = py;
    out.indices.resize(nbytes);
    std::memcpy(out.indices.data(), ptr + 12, nbytes);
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

bool GbaFont::load_mem(const uint8_t* ptr, size_t len) {
    if (!ptr || len < 12 || std::memcmp(ptr, "UFNT", 4) != 0) return false;
    uint16_t gdata_len = 0;
    std::memcpy(&first, ptr + 4, 2);
    std::memcpy(&last, ptr + 6, 2);
    std::memcpy(&height, ptr + 8, 2);
    std::memcpy(&gdata_len, ptr + 10, 2);
    size_t n = size_t(last - first + 1);
    if (12 + n + n * 2 + gdata_len > len) return false;
    widths.resize(n);
    offsets.resize(n);
    data.resize(gdata_len);
    std::memcpy(widths.data(), ptr + 12, n);
    std::memcpy(offsets.data(), ptr + 12 + n, n * 2);
    std::memcpy(data.data(), ptr + 12 + n + n * 2, gdata_len);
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
                case 0x81: out.push_back(0x80); break; // Á
                case 0x89: out.push_back(0x88); break; // É
                case 0x8D: out.push_back(0x8C); break; // Í
                case 0x91: out.push_back(0x8F); break; // Ñ
                case 0x93: out.push_back(0x91); break; // Ó
                case 0x9A: out.push_back(0x97); break; // Ú
                case 0xA0: out.push_back(0x9A); break; // à
                case 0xA1: out.push_back(0x9B); break; // á
                case 0xA7: out.push_back(0xA1); break; // ç
                case 0xA9: out.push_back(0xA3); break; // é
                case 0xAD: out.push_back(0xA7); break; // í
                case 0xB1: out.push_back(0xAA); break; // ñ
                case 0xB3: out.push_back(0xAC); break; // ó
                case 0xBA: out.push_back(0xB2); break; // ú
                case 0xBC: out.push_back(0xB4); break; // ü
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

    // Precompute per-row opaque Layer-2 spans (skips ~90% of empty foreground pixels at 60 FPS on PSP!)
    fg_min_x.assign(h, w);
    fg_max_x.assign(h, 0);
    for (int y = 0; y < h; ++y) {
        const uint16_t* row = fg16.data() + size_t(y) * size_t(w);
        int lo = w, hi = 0;
        for (int x = 0; x < w; ++x) {
            if (row[x] & 0x8000u) {
                if (x < lo) lo = x;
                hi = x + 1;
            }
        }
        fg_min_x[y] = static_cast<uint16_t>(lo);
        fg_max_x[y] = static_cast<uint16_t>(hi);
    }
    return true;
}

uint8_t RealRoom::collision_at(int px, int py) const {
    int gx = px >> 3;
    int gy = py >> 3;
    if (px < 0 || py < 0 || gx >= col_w || gy >= col_h) return 3;
    return col_grid[size_t(gy) * size_t(col_w) + size_t(gx)];
}

// EXACT GBA 8x8 + 2:1 sub-pixel isometric diagonal collision decoder!
// Bit 6 (0x40) is the Layer-2 occlusion flag (64=floor behind fence, 65=stairs, 67=solid fence, 101=road behind wall).
// Codes 12..19 are exact 2:1 isometric half-planes across 16x8 pairs:
//   12,13: bottom-right '/' wall   14,15: bottom-left '\' wall
//   16,17: top-right '\' wall      18,19: top-left '/' wall
bool RealRoom::is_walkable_point(float fx, float fy) const {
    if (fx < 0.0f || fy < 0.0f) return false;
    int ix = static_cast<int>(fx);
    int iy = static_cast<int>(fy);
    int gx = ix >> 3;
    int gy = iy >> 3;
    if (gx < 0 || gy < 0 || gx >= col_w || gy >= col_h) return false;

    uint8_t raw = col_grid[size_t(gy) * size_t(col_w) + size_t(gx)];
    uint8_t base = raw & 0x3Fu;
    if (base == 0 || base == 1 || base == 37) return true;
    if (base < 12 || base > 19) return false;

    float lx = fx - static_cast<float>(gx * 8);
    float ly = fy - static_cast<float>(gy * 8);
    switch (base) {
        case 12: return (2.0f * ly + lx) <= 16.0f;
        case 13: return (2.0f * ly + lx) <= 8.0f;
        case 14: return (2.0f * ly) <= lx;
        case 15: return (2.0f * ly) <= (8.0f + lx);
        case 16: return (2.0f * ly) >= lx;
        case 17: return (2.0f * ly) >= (8.0f + lx);
        case 18: return (2.0f * ly + lx) >= 16.0f;
        case 19: return (2.0f * ly + lx) >= 8.0f;
        default: return false;
    }
}

bool RealRoom::is_walkable(int px, int py) const {
    return is_walkable_point(static_cast<float>(px) + 0.5f, static_cast<float>(py) + 0.5f);
}

bool RealRoom::is_stairs_at(float fx, float fy) const {
    return (collision_at(static_cast<int>(fx), static_cast<int>(fy)) & 0x3Fu) == 1;
}

bool StringBank::load_mem(const uint8_t* buf, size_t len) {
    if (!buf || len < 8 || std::memcmp(buf, "USTR", 4) != 0) return false;
    uint32_t count = 0;
    std::memcpy(&count, buf + 4, 4);
    strings.clear();
    strings.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t off = 0;
        std::memcpy(&off, buf + 8 + i * 4, 4);
        if (off < len) strings.emplace_back(reinterpret_cast<const char*>(buf + off));
        else strings.emplace_back("");
    }
    return true;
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
    return load_mem(buf.data(), buf.size());
}

const std::string& StringBank::get(size_t idx) const {
    static const std::string empty;
    return idx < strings.size() ? strings[idx] : empty;
}

// ============================================================================
// Save / Load System v2 (PC & PSP Memory Stick compatible)
// ============================================================================

struct SaveHeader {
    char magic[4]; // "USAV"
    uint32_t version;
    int32_t gender, skin_tone, hair_style, hair_color, shirt_color, pants_color, rep_group;
    int32_t cur_room, simoleons, story_stage, goal_bits;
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
    hdr.version = 2;
    hdr.gender = player_app_.gender;
    hdr.skin_tone = player_app_.skin_tone;
    hdr.hair_style = player_app_.hair_style;
    hdr.hair_color = player_app_.hair_color;
    hdr.shirt_color = player_app_.shirt_color;
    hdr.pants_color = player_app_.pants_color;
    hdr.rep_group = player_app_.rep_group;
    hdr.cur_room = cur_room_;
    hdr.simoleons = simoleons_;
    hdr.story_stage = story_stage_;
    hdr.goal_bits = (goal_washed_ ? 1 : 0) | (goal_ate_ ? 2 : 0) |
                    (goal_showered_ ? 4 : 0) | (goal_met_darius_ ? 8 : 0);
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
    if (std::fread(&hdr, sizeof(hdr), 1, f) != 1 || std::memcmp(hdr.magic, "USAV", 4) != 0 || hdr.version != 2) {
        std::fclose(f);
        return false;
    }

    player_app_.gender = std::clamp<int>(hdr.gender, 0, 1);
    player_app_.skin_tone = std::clamp<int>(hdr.skin_tone, 0, 3);
    player_app_.hair_style = std::clamp<int>(hdr.hair_style, 0, 3);
    player_app_.hair_color = std::clamp<int>(hdr.hair_color, 0, 5);
    player_app_.shirt_color = std::clamp<int>(hdr.shirt_color, 0, 5);
    player_app_.pants_color = std::clamp<int>(hdr.pants_color, 0, 4);
    player_app_.rep_group = std::clamp<int>(hdr.rep_group, 0, 3);
    hdr.player_name[23] = '\0';
    player_app_.name = hdr.player_name[0] ? hdr.player_name : "Urb";

    simoleons_ = hdr.simoleons;
    story_stage_ = std::clamp<int>(hdr.story_stage, 0, 2);
    goal_washed_ = (hdr.goal_bits & 1) != 0;
    goal_ate_ = (hdr.goal_bits & 2) != 0;
    goal_showered_ = (hdr.goal_bits & 4) != 0;
    goal_met_darius_ = (hdr.goal_bits & 8) != 0;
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
    if (cur_room_data_.is_walkable_point(hdr.px, hdr.py)) {
        px_ = hdr.px;
        py_ = hdr.py;
    }
    opening_cutscene_pending_ = false;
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
    const int repeat = (output_rate >= 40000) ? 2 : 1;
    int out_i = 0;
    while (out_i < frames) {
        int32_t acc = 0;

        int bi = cur_bgm_.load(std::memory_order_relaxed);
        if (bi >= 0 && bi < 3 && !bgm_clips_[bi].samples.empty()) {
            const auto& s = bgm_clips_[bi].samples;
            int p = bgm_pos_.load(std::memory_order_relaxed);
            if (p < 0 || p >= static_cast<int>(s.size())) p = 0;
            acc += (static_cast<int32_t>(s[p]) * 180) >> 8;
            ++p;
            if (p >= static_cast<int>(s.size())) p = 0;
            bgm_pos_.store(p, std::memory_order_relaxed);
        }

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

    const auto& sk = SKINS[std::clamp<int>(app.skin_tone, 0, 3)];
    const auto& hr = HAIRS[std::clamp<int>(app.hair_color, 0, 5)];
    const auto& sh = SHIRTS[std::clamp<int>(app.shirt_color, 0, 5)];
    const auto& pn = PANTS[std::clamp<int>(app.pants_color, 0, 4)];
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
// Init, Screen Switching & Dynamic Room Population
// ============================================================================

bool UrbzGame::init(const std::string& asset_dir, const std::string& save_path, ProgressCb on_progress) {
    init_lut5551();
    auto report = [&](const char* msg, int pct) {
        if (on_progress) on_progress(msg, pct);
    };
    asset_dir_ = asset_dir;
    save_path_ = save_path;
    gba_fb_.assign(GBA_W * GBA_H, 0xFF000000u);

    report("Leyendo paquete urbz_core.upak...", 10);

    // Load single sequential archive into temp RAM (835 files in 1 read -> <0.6s on real PSP!)
    UpakArchive upak;
    const bool has_upak = upak.load(asset_dir + "/urbz_core.upak");

    auto get_utex = [&](const std::string& rel, Sprite& out) -> bool {
        if (has_upak) {
            size_t len = 0;
            if (const uint8_t* p = upak.find(rel, len)) return load_utex_mem(p, len, out);
        }
        return load_utex(asset_dir + "/" + rel, out);
    };
    auto get_u8tx = [&](const std::string& rel, IndexedSprite& out) -> bool {
        if (has_upak) {
            size_t len = 0;
            if (const uint8_t* p = upak.find(rel, len)) return load_u8tx_mem(p, len, out);
        }
        return load_u8tx(asset_dir + "/" + rel, out);
    };
    auto get_font = [&](const std::string& rel, GbaFont& out) -> bool {
        if (has_upak) {
            size_t len = 0;
            if (const uint8_t* p = upak.find(rel, len)) return out.load_mem(p, len);
        }
        return out.load(asset_dir + "/" + rel);
    };

    if (FILE* sf = std::fopen(save_path_.c_str(), "rb")) {
        SaveHeader tmp{};
        if (std::fread(&tmp, sizeof(tmp), 1, sf) == 1 &&
            std::memcmp(tmp.magic, "USAV", 4) == 0 && tmp.version == 2) {
            has_save_ = true;
            title_cursor_ = 1;
        }
        std::fclose(sf);
    }

    report("Cargando textos y fuentes GBA...", 25);
    {
        size_t slen = 0;
        if (has_upak) {
            if (const uint8_t* sp = upak.find("strings_es.ustr", slen)) texts_.load_mem(sp, slen);
        } else {
            texts_.load(asset_dir + "/strings_es.ustr");
        }
    }

    if (!get_font("fonts/font_hud_9.ufnt", font_hud_) ||
        !get_font("fonts/font_ui_10.ufnt", font_ui_) ||
        !get_font("fonts/font_big_16.ufnt", font_big_)) {
        std::fprintf(stderr, "Error cargando fuentes reales GBA (.ufnt) desde %s\n", asset_dir.c_str());
        return false;
    }

    report("Cargando intro real, UI y retratos 3D...", 42);

    char rel_buf[128];
    get_utex("ui/splash_ea.utex", ui_splash_ea_);
    get_utex("ui/splash_maxis.utex", ui_splash_maxis_);
    get_utex("ui/intro_tower.utex", ui_intro_tower_);
    get_utex("ui/job_window_art.utex", ui_job_window_art_);
    get_utex("ui/title_bg.utex", ui_title_bg_);
    for (int i = 0; i < 5; ++i) {
        std::snprintf(rel_buf, sizeof(rel_buf), "ui/title_static_%d.utex", i);
        get_utex(rel_buf, ui_title_static_[i]);
    }
    get_utex("ui/title_logo_es.utex", ui_title_logo_es_);
    get_utex("ui/create_bg_tile.utex", ui_create_bg_tile_);
    get_utex("ui/create_frame.utex", ui_create_frame_);
    get_utex("ui/create_sel_bar.utex", ui_create_sel_bar_);
    get_utex("ui/btn_a.utex", ui_btn_a_);
    get_utex("ui/hud_bottom.utex", ui_hud_bottom_);
    get_utex("ui/menu_actions.utex", ui_menu_actions_);
    get_utex("ui/menu_buy.utex", ui_menu_buy_);
    get_utex("ui/dialog_box.utex", ui_dialog_box_);
    get_utex("ui/bubble_excl.utex", ui_bubble_excl_);
    for (int i = 0; i < 8; ++i) {
        std::snprintf(rel_buf, sizeof(rel_buf), "ui/plumbob_%d.utex", i);
        get_utex(rel_buf, ui_plumbob_[i]);
    }
    for (int i = 0; i < 20; ++i) {
        std::snprintf(rel_buf, sizeof(rel_buf), "portraits/portrait_%02d.utex", i);
        get_utex(rel_buf, portraits_[i]);
    }

    report("Cargando sprites de Urbz (desde RAM)...", 60);

    const char* g_names[2] = { "male", "female" };
    for (int g = 0; g < 2; ++g) {
        for (int d = 0; d < 5; ++d) {
            std::snprintf(rel_buf, sizeof(rel_buf), "sprites/chars/%s_body_idle_d%d_f00.u8tx", g_names[g], d);
            get_u8tx(rel_buf, genders_[g].body_idle[d]);
            for (int f = 0; f < 12; ++f) {
                std::snprintf(rel_buf, sizeof(rel_buf), "sprites/chars/%s_body_walk_d%d_f%02d.u8tx", g_names[g], d, f);
                IndexedSprite sp;
                if (get_u8tx(rel_buf, sp)) genders_[g].body_walk[d].push_back(std::move(sp));
            }
            for (int h = 0; h < 4; ++h) {
                std::snprintf(rel_buf, sizeof(rel_buf), "sprites/chars/%s_hair%d_idle_d%d_f00.u8tx", g_names[g], h, d);
                get_u8tx(rel_buf, genders_[g].head_idle[h][d]);
                for (int f = 0; f < 12; ++f) {
                    std::snprintf(rel_buf, sizeof(rel_buf), "sprites/chars/%s_hair%d_walk_d%d_f%02d.u8tx", g_names[g], h, d, f);
                    IndexedSprite sp;
                    if (get_u8tx(rel_buf, sp)) genders_[g].head_walk[h][d].push_back(std::move(sp));
                }
            }
        }
        std::snprintf(rel_buf, sizeof(rel_buf), "sprites/chars/%s_body_act_d4_f00.u8tx", g_names[g]);
        IndexedSprite ab;
        if (get_u8tx(rel_buf, ab)) genders_[g].body_act.push_back(std::move(ab));
        for (int h = 0; h < 4; ++h) {
            std::snprintf(rel_buf, sizeof(rel_buf), "sprites/chars/%s_hair%d_act_d4_f00.u8tx", g_names[g], h);
            IndexedSprite ah;
            if (get_u8tx(rel_buf, ah)) genders_[g].head_act[h].push_back(std::move(ah));
        }
    }

    report("Cargando muebles...", 75);
    furn_sprites_.resize(86);
    for (int i = 0; i < 86; ++i) {
        std::snprintf(rel_buf, sizeof(rel_buf), "sprites/furniture/furn_%02d.utex", i);
        get_utex(rel_buf, furn_sprites_[i]);
    }

    // Free temp UPAK blob BEFORE loading audio & room so PSP-1000 peak RAM stays ultra-low!
    upak.index.clear();
    upak.blob.clear();
    upak.blob.shrink_to_fit();

    report("Cargando musica y SFX Krawall...", 88);
    bgm_clips_[0].load(asset_dir + "/audio/bgm_title.upcm");
    bgm_clips_[1].load(asset_dir + "/audio/bgm_urbania.upcm");
    bgm_clips_[2].load(asset_dir + "/audio/bgm_chill.upcm");
    sfx_clips_[0].load(asset_dir + "/audio/sfx_click.upcm");
    sfx_clips_[1].load(asset_dir + "/audio/sfx_confirm.upcm");
    sfx_clips_[2].load(asset_dir + "/audio/sfx_cash.upcm");
    sfx_clips_[3].load(asset_dir + "/audio/sfx_talk.upcm");
    audio_ready_ = true;

    player_app_ = { 0, 0, 2, 0, 0, 0, 0, "Urb" };
    populate_rooms();
    set_room(2, false);
    screen_ = GameScreen::INTRO_SPLASH;
    splash_timer_ = 0.0f;
    play_bgm(0);
    report("Listo! Iniciando...", 100);
    return true;
}

void UrbzGame::set_screen(GameScreen s) {
    screen_ = s;
    if (s == GameScreen::INTRO_SPLASH) {
        splash_timer_ = 0.0f;
        play_bgm(0);
    } else if (s == GameScreen::TITLE) {
        title_menu_open_ = false;
        play_bgm(0);
    } else if (s == GameScreen::CREATE_A_BOD) {
        cab_phase_ = 0;
        cab_cursor_ = 0;
        cab_scroll_ = 0;
        quiz_q_ = 0;
        quiz_cursor_ = 0;
        quiz_done_ = false;
        for (int i = 0; i < 4; ++i) quiz_scores_[i] = 0;
        cab_confirm_open_ = false;
        play_bgm(1);
    } else if (s == GameScreen::INTRO_CINEMATIC) {
        cine_timer_ = 0.0f;
        cine_slide_ = 0;
        play_bgm(1);
    } else if (s == GameScreen::MINIGAME_WINDOWS) {
        start_window_minigame();
    } else {
        play_bgm(ROOMS_META[cur_room_].bgm_idx);
    }
}

void UrbzGame::start_window_minigame() {
    screen_ = GameScreen::MINIGAME_WINDOWS;
    mg_intro_card_ = true;
    mg_player_x_ = 240.0f;
    mg_scroll_y_ = 160.0f;
    mg_timer_ = 0.0f;
    mg_wipe_timer_ = 0.0f;
    mg_cleaned_ = 0;
    mg_hits_ = 0;
    mg_smudges_.clear();
    static const float SX[6] = { 84.0f, 152.0f, 224.0f, 296.0f, 368.0f, 412.0f };
    static const float SY[6] = { 132.0f, 118.0f, 134.0f, 120.0f, 130.0f, 116.0f };
    for (int i = 0; i < 6; ++i) mg_smudges_.push_back({ SX[i], SY[i], false });
    mg_drops_.clear();
    for (int i = 0; i < 3; ++i) {
        mg_drops_.push_back({ 90.0f + i * 145.0f, -40.0f - i * 85.0f, 92.0f + i * 14.0f, true });
    }
    play_bgm(1);
}

void UrbzGame::set_cab_phase(int phase) {
    cab_phase_ = std::clamp<int>(phase, 0, 3);
    cab_cursor_ = 0;
    cab_scroll_ = 0;
    quiz_q_ = 0;
    quiz_cursor_ = 0;
    quiz_done_ = false;
    cab_confirm_open_ = false;
}

void UrbzGame::force_dialog_preview() {
    for (size_t i = 0; i < npcs_.size(); ++i) {
        if (npcs_[i].room_idx == cur_room_) {
            dialog_open_ = true;
            dialog_seq_.clear();
            dialog_seq_idx_ = -1;
            dialog_title_ = npcs_[i].name;
            dialog_text_ = npcs_[i].line_chat;
            dialog_portrait_ = npcs_[i].portrait_idx;
            return;
        }
    }
}

void UrbzGame::force_start_menu_preview() {
    screen_ = GameScreen::PLAYING;
    start_menu_open_ = true;
    start_menu_tab_ = 0;
    start_menu_cursor_ = 0;
}

void UrbzGame::force_opening_scene_preview() {
    screen_ = GameScreen::PLAYING;
    story_stage_ = 0;
    set_room(2, false);
    start_cris_intro_dialog();
}

void UrbzGame::populate_rooms() {
    objects_.clear();
    npcs_.clear();

    // --- ROOM 0: Ático Incompleto / Apartamento (Room 19) ---
    objects_.push_back({ 0, 415.0f, 160.0f, 14.0f, 79, "Ordenador",       "Usar ordenador",  45, 6, 0.40f, 1.8f, -1, false });
    objects_.push_back({ 0, 355.0f, 195.0f, 13.0f, 57, "Sillón urbano",   "Descansar",       42, 4, 0.38f, 1.5f, -1, false });
    objects_.push_back({ 0, 152.0f, 268.0f, 13.0f, 3,  "Mesa de cocina",  "Comer algo",      44, 0, 0.44f, 1.6f, -1, false });
    objects_.push_back({ 0, 262.0f, 196.0f, 11.0f, 14, "Ducha / Espejo",  "Ducharse",        43, 1, 0.50f, 1.6f, -1, false });
    objects_.push_back({ 0, 306.0f, 288.0f, 13.0f, 81, "Máquina Arcade",  "Jugar arcade",    46, 6, 0.42f, 1.7f, -1, false });
    objects_.push_back({ 0, 445.0f, 190.0f, 11.0f, 9,  "Planta tropical", "Regar planta",    42, 7, 0.28f, 1.2f, -1, false });
    objects_.push_back({ 0, 210.0f, 358.0f, 0.0f,  -1, "Puerta salida",   "Bajar a Torre del Rey", -1, -2, 0.0f, 0.0f, 1, false });

    npcs_.push_back({ 0, 345.0f, 245.0f, 3, true, "Giusseppe Mezzoalto", 10,
        { 0, 1, 3, 3, 5, 2, 0, "Giusseppe" }, 28, 0.0f,
        "¡Eh, colega! Este ático tiene potencial, pero primero date una ducha y pásate por el vestíbulo.",
        "¡Jaja! Con ese humor podrías venderle aire al tío Millonetis.",
        "¡Gracias! Ese estilo tuyo va a romper las calles de Miniópolis." });

    // --- ROOM 1: Torre del Rey - Vestíbulo (Room 45) ---
    objects_.push_back({ 1, 244.0f, 296.0f, 0.0f, -1, "Máquina expendedora", "Comer gratis",     44, 0, 0.50f, 1.4f, -1, false });
    objects_.push_back({ 1, 295.0f, 330.0f, 0.0f, -1, "Ordenador recepción", "Trabajar (+$45)",  45, 6, 0.35f, 1.6f, -1, false });
    objects_.push_back({ 1, 118.0f, 368.0f, 0.0f, -1, "Sofá del vestíbulo",  "Descansar",        42, 4, 0.35f, 1.4f, -1, false });
    objects_.push_back({ 1, 345.0f, 198.0f, 0.0f, -1, "Puerta al Ático",     "Ir al Ático",      -1, -2, 0.0f, 0.0f, 0, false });
    objects_.push_back({ 1, 174.0f, 182.0f, 0.0f, -1, "Escaleras Azotea",    "Subir a la Azotea",-1, -2, 0.0f, 0.0f, 2, false });
    objects_.push_back({ 1, 140.0f, 395.0f, 0.0f, -1, "Salida a la calle",   "Salir a Miniópolis",-1,-2, 0.0f, 0.0f, 3, false });

    npcs_.push_back({ 1, 225.0f, 325.0f, 3, false, "Lali Tigante", 17,
        { 1, 0, 3, 1, 2, 1, 3, "Lali Tigante" }, 35, 0.0f,
        "¡Bienvenido a la Torre del Rey! La máquina expendedora está estropeada y suelta comida gratis.",
        "¡Jajaja! Me alegraste la guardia en recepción.",
        "¡Qué amable eres! Te irá genial aquí en Miniópolis." });

    npcs_.push_back({ 1, 260.0f, 195.0f, 4, false, "Lincoln Broadsheet", 16,
        { 0, 0, 2, 0, 4, 0, 1, "Lincoln" }, 30, 0.0f,
        "Soy Lincoln, del periódico local. Si ves al tío Millonetis rondando la torre, ten mucho ojo con él...",
        "¡Buenísimo! Lo voy a publicar en la columna de humor de mañana.",
        "Gracias por el apoyo. El periodismo independiente necesita amigos como tú." });

    // --- ROOM 2: Torre del Rey - Azotea (Room 0 — EXACT GBA OPENING SCENE!) ---
    objects_.push_back({ 2, 114.0f, 290.0f, 0.0f, -1, "Cartel Limpiacristales", "Limpiar ventanas (+$60)", -1, -3, 0.0f, 2.2f, -1, false });
    objects_.push_back({ 2,  92.0f, 366.0f, 0.0f, -1, "Escaleras Torre del Rey","Bajar al Vestíbulo",      -1, -2, 0.0f, 0.0f,  1, false });

    npcs_.push_back({ 2, 286.0f, 298.0f, 3, true, "Cris Cardo", 14,
        { 1, 0, 1, 0, 2, 1, 0, "Cris Cardo" }, 30, 0.0f,
        "¿Ya terminaste de limpiar las ventanas? Dirígete al cartel azul a la izquierda de la cancha.",
        "¡Ja! A ver si limpias tan rápido como cuentas chistes.",
        "Vale, vale... quizá no causes tantos problemas después de todo." });

    npcs_.push_back({ 2, 412.0f, 344.0f, 3, true, "Tío Millonetis", 5,
        { 0, 0, 1, 3, 5, 2, 3, "Tío Millonetis" }, 10, 0.0f,
        "¡Ajá! ¿Así que tú eres el limpiacristales? ¡Esta torre y toda Miniópolis pronto me pertenecerán!",
        "¿Un chiste? ¡El tiempo es oro y tú me estás haciendo perder millones!",
        "Hmph... al menos sabes reconocer el verdadero poder cuando lo ves." });

    // --- ROOM 3: Plaza de Miniópolis (Room 16) ---
    objects_.push_back({ 3, 575.0f, 695.0f, 0.0f, -1, "Portal Ático",        "Entrar al Ático",  -1, -2, 0.0f, 0.0f, 0, false });
    objects_.push_back({ 3, 665.0f, 695.0f, 0.0f, -1, "Torre del Rey",       "Ir al Vestíbulo",  -1, -2, 0.0f, 0.0f, 1, false });
    npcs_.push_back({ 3, 650.0f, 650.0f, 4, false, "Darius", 6,
        { 0, 3, 1, 3, 2, 2, 0, "Darius" }, 45, 0.0f,
        "¿Qué tal? Me llamo Darius. Si quieres ganarte respeto en Miniópolis, pásate por el Club y haz contactos.",
        "¡Jaja, qué buena! Tienes el flow perfecto para esta ciudad.",
        "¡Respeto total! Con esa actitud llegarás lejos en Miniópolis." });

    // --- ROOM 4: Despacho de Millonetis (Room 18) ---
    objects_.push_back({ 4, 280.0f, 255.0f, 0.0f, -1, "Salida Despacho", "Volver a Torre del Rey", -1, -2, 0.0f, 0.0f, 1, false });
    npcs_.push_back({ 4, 355.0f, 235.0f, 3, true, "Misty Waters", 15,
        { 1, 0, 3, 1, 3, 4, 3, "Misty Waters" }, 32, 0.0f,
        "Esta es la planta ejecutiva de la Torre del Rey. ¡Mantén tu Rep alta si quieres entrar al club VIP!",
        "¡Jiji! Qué gracioso eres, deberías venir a mis fiestas.",
        "¡Oh, qué dulce! Tu look también es súper elegante." });

    // --- ROOM 5: Comisaría y Cárcel (Room 38) ---
    objects_.push_back({ 5, 420.0f, 235.0f, 0.0f, -1, "Salida Comisaría", "Volver a Miniópolis", -1, -2, 0.0f, 0.0f, 3, false });
    npcs_.push_back({ 5, 505.0f, 222.0f, 3, true, "Inspector Norio", 7,
        { 0, 1, 1, 0, 4, 3, 1, "Inspector Norio" }, 20, 0.0f,
        "¡Ojo con meterte en líos en Miniópolis o acabarás pasando la noche entre rejas!",
        "Hm... no está mal el chiste, pero mantente dentro de la ley.",
        "Se agradece la cooperación ciudadana." });

    // --- ROOM 6: Club Xizzle / Urbania (Room 24) ---
    objects_.push_back({ 6, 315.0f, 255.0f, 0.0f, -1, "Salida del Club", "Volver a Miniópolis", -1, -2, 0.0f, 0.0f, 3, false });
    npcs_.push_back({ 6, 390.0f, 235.0f, 3, true, "Roxanna Moxie", 4,
        { 1, 0, 2, 2, 1, 2, 2, "Roxanna" }, 40, 0.0f,
        "¡Bienvenidos al club! Aquí se reúne la gente con más estilo y creatividad de toda Miniópolis.",
        "¡Jajaja! ¡Ese humor eléctrico me encanta!",
        "¡Gracias! ¡Tu look destaca muchísimo bajo estas luces!" });

    // --- ROOM 7: Piso Dúplex (Room 20) ---
    objects_.push_back({ 7, 430.0f, 380.0f, 0.0f, -1, "Puerta Dúplex", "Volver a Miniópolis", -1, -2, 0.0f, 0.0f, 3, false });
    npcs_.push_back({ 7, 515.0f, 360.0f, 3, true, "Ewan Watahmee", 8,
        { 0, 1, 3, 0, 2, 1, 2, "Ewan" }, 35, 0.0f,
        "¡Aloha! Si ahorras suficientes Simoleons podrás mudarte a un dúplex de lujo como este.",
        "¡Jajaja! ¡Qué buena onda traes hoy!",
        "¡Eres un crack! Pásate cuando quieras a relajarte." });

    // --- ROOM 8: Barriada Sim - Glasstown (Room 13) ---
    objects_.push_back({ 8, 705.0f, 555.0f, 0.0f, -1, "Estación Metro", "Volver a Miniópolis", -1, -2, 0.0f, 0.0f, 3, false });
    npcs_.push_back({ 8, 785.0f, 540.0f, 3, true, "Yaya Bernarda", 12,
        { 1, 2, 0, 3, 3, 4, 2, "Yaya Bernarda" }, 50, 0.0f,
        "¡Hola cariño! Bienvenido a la Barriada Sim. ¡Este barrio tiene alma, música y los mejores secretos!",
        "¡Ay, qué risa me das, cielo! Nunca pierdas esa alegría.",
        "¡Qué educado! Así da gusto recibir visitas en el barrio." });

    // --- ROOM 9: Pantano del Bayou (Room 1) ---
    objects_.push_back({ 9, 560.0f, 240.0f, 0.0f, -1, "Barca de vuelta", "Volver a Barriada Sim", -1, -2, 0.0f, 0.0f, 8, false });
    npcs_.push_back({ 9, 640.0f, 228.0f, 3, true, "Fantasma Pritchard", 9,
        { 0, 0, 1, 4, 2, 2, 2, "Pritchard" }, 20, 0.0f,
        "Uuuuuh... pocos Urbz se atreven a cruzar los puentes del Bayou al anochecer...",
        "¡Jajaja! ¡Incluso un fantasma sabe apreciar un buen chiste!",
        "Gracias, mortal... quizá no te asuste esta noche." });
}

void UrbzGame::start_new_story_game() {
    populate_rooms();
    story_stage_ = 0;
    goal_washed_ = false;
    goal_ate_ = false;
    goal_showered_ = false;
    goal_met_darius_ = false;
    simoleons_ = 150;
    game_minutes_ = 9.0f * 60.0f;
    motives_[0] = 0.65f; motives_[1] = 0.68f; motives_[2] = 0.78f; motives_[3] = 0.62f;
    motives_[4] = 0.75f; motives_[5] = 0.88f; motives_[6] = 0.64f; motives_[7] = 0.75f;

    set_room(2, true); // Start on King Tower Rooftop!
    p_dir_ = 2;
    facing_left_ = false; // Facing Cris Cardo!
    opening_cutscene_pending_ = true;
    opening_delay_ = 0.45f;
    screen_ = GameScreen::PLAYING;
    play_bgm(ROOMS_META[2].bgm_idx);
}

void UrbzGame::start_dialog_sequence(std::vector<DialogStep> seq, int on_finish_event) {
    if (seq.empty()) return;
    dialog_seq_ = std::move(seq);
    dialog_seq_idx_ = 0;
    dialog_choice_cursor_ = 0;
    dialog_on_finish_event_ = on_finish_event;
    dialog_open_ = true;
    dialog_title_ = dialog_seq_[0].speaker;
    dialog_portrait_ = dialog_seq_[0].portrait;
    dialog_text_ = dialog_seq_[0].text;
    play_sfx(3);
}

void UrbzGame::start_cris_intro_dialog() {
    // EXACT Spanish ROM dialogue (strings 5782..5786) with real interactive player choice!
    std::vector<DialogStep> seq;
    seq.push_back({ "Cris Cardo", 14, format_rom_str(5782), format_rom_str(5783), format_rom_str(5785), 1, 2 });
    seq.push_back({ "Cris Cardo", 14, format_rom_str(5784), "", "", -2, -2 });
    seq.push_back({ "Cris Cardo", 14, format_rom_str(5786), "", "", -2, -2 });
    start_dialog_sequence(std::move(seq), 1);
}

void UrbzGame::start_cris_fired_dialog() {
    // EXACT Spanish ROM firing & attic offer sequence (strings 5787..5827)!
    std::vector<DialogStep> seq;
    // 0: "Te despido." -> Choice "¿Cómo?" / "¿Te las piras?"
    seq.push_back({ "Cris Cardo", 14, format_rom_str(5787), format_rom_str(5788), format_rom_str(5789), 1, 2 });
    // 1: Polite firing -> jump to 3
    seq.push_back({ "Cris Cardo", 14, format_rom_str(5790), "", "", 3, 3 });
    // 2: Blunt firing -> jump to 3
    seq.push_back({ "Cris Cardo", 14, format_rom_str(5791), "", "", 3, 3 });
    // 3: Sr. Reyes sold the skyscraper
    seq.push_back({ "Cris Cardo", 14, format_rom_str(5794), "", "", 4, 4 });
    // 4: Tío Millonetis bought it & fired everyone
    seq.push_back({ "Cris Cardo", 14, format_rom_str(5797), "", "", 5, 5 });
    // 5: Offer tutorial? (5800) -> 5802 ("¡Sí! Dame algunos consejos.") / 5803 ("Está bien...")
    seq.push_back({ "Cris Cardo", 14, format_rom_str(5800), format_rom_str(5802), format_rom_str(5803), 6, 9 });
    // 6..8: Authentic controls tutorial from ROM (5804, 5807, 5809)
    seq.push_back({ "Cris Cardo", 14, format_rom_str(5804), "", "", 7, 7 });
    seq.push_back({ "Cris Cardo", 14, format_rom_str(5807), "", "", 8, 8 });
    seq.push_back({ "Cris Cardo", 14, format_rom_str(5809), "", "", 9, 9 });
    // 9: Player asks to stay -> Cris lets you live in the unfinished attic! (5823)
    seq.push_back({ "Cris Cardo", 14, format_rom_str(5823), format_rom_str(5824), format_rom_str(5825), 10, 10 });
    // 10: Free vending machine + shower & eat instructions (5827) -> END
    seq.push_back({ "Cris Cardo", 14, format_rom_str(5827), "", "", -2, -2 });

    start_dialog_sequence(std::move(seq), 2);
}

void UrbzGame::set_room(int room_idx, bool do_fade, float custom_x, float custom_y) {
    cur_room_ = std::clamp<int>(room_idx, 0, NUM_ROOMS - 1);
    const auto& meta = ROOMS_META[cur_room_];

    cur_room_data_.id = meta.id;
    cur_room_data_.name = meta.name;
    cur_room_data_.load(asset_dir_ + "/rooms/" + std::string(meta.id) + ".urmap");

    menu_open_ = false;
    start_menu_open_ = false;
    dialog_open_ = false;
    using_object_ = false;
    buy_mode_ = false;
    fade_timer_ = do_fade ? 0.24f : 0.0f;
    door_cooldown_ = 0.75f;

    px_ = (custom_x >= 0.0f) ? custom_x : meta.spawn_x;
    py_ = (custom_y >= 0.0f) ? custom_y : meta.spawn_y;
    p_vx_ = 0.0f;
    p_vy_ = 0.0f;
    p_dir_ = 4;
    facing_left_ = false;

    if (screen_ == GameScreen::PLAYING) {
        play_bgm(meta.bgm_idx);
    }

    int vw = zoom_2x_ ? (SCREEN_W / 2) : SCREEN_W;
    int vh = zoom_2x_ ? (VIEW_H / 2) : VIEW_H;
    cam_x_ = px_ - vw * 0.5f;
    cam_y_ = (py_ - 16.0f) - vh * 0.5f;
}

// ============================================================================
// GBA-Faithful Physics, Sub-Pixel 2:1 Wall Sliding & Auto-Doors
// ============================================================================

bool UrbzGame::collides_at(float wx, float wy) const {
    // Tight authentic GBA 5-point foot diamond (hugs 2:1 diagonal walls smoothly!)
    if (!cur_room_data_.is_walkable_point(wx,        wy) ||
        !cur_room_data_.is_walkable_point(wx - 4.0f, wy) ||
        !cur_room_data_.is_walkable_point(wx + 4.0f, wy) ||
        !cur_room_data_.is_walkable_point(wx,        wy - 2.2f) ||
        !cur_room_data_.is_walkable_point(wx,        wy + 2.2f)) {
        return true;
    }
    for (const auto& o : objects_) {
        if (o.room_idx != cur_room_ || o.radius <= 0.0f) continue;
        float dx = wx - o.x;
        float dy = (wy - o.y) * 1.55f;
        if (dx * dx + dy * dy < o.radius * o.radius) return true;
    }
    for (const auto& n : npcs_) {
        if (n.room_idx != cur_room_) continue;
        float dx = wx - n.x;
        float dy = (wy - n.y) * 1.55f;
        if (dx * dx + dy * dy < 11.5f * 11.5f) return true;
    }
    return false;
}

void UrbzGame::move_player_with_sliding(float dx, float dy) {
    float dist = std::sqrt(dx * dx + dy * dy);
    if (dist < 1e-4f) return;

    int steps = std::max(1, static_cast<int>(std::ceil(dist / 2.0f)));
    float sx = dx / static_cast<float>(steps);
    float sy = dy / static_cast<float>(steps);

    // Isometric 2:1 wall tangent unit vectors: (\) and (/)
    static constexpr float TX = 0.89442719f;
    static constexpr float TY = 0.44721360f;

    for (int s = 0; s < steps; ++s) {
        if (!collides_at(px_ + sx, py_ + sy)) {
            px_ += sx;
            py_ += sy;
            continue;
        }
        // Project onto both 2:1 isometric wall tangents + cardinal axes, pick furthest legal slide!
        float best_x = px_, best_y = py_;
        float best_prog = 0.0f;

        float dot1 = sx * TX + sy * TY;
        float dot2 = sx * TX - sy * TY;
        float cands[4][2] = {
            { dot1 * TX, dot1 * TY },
            { dot2 * TX, -dot2 * TY },
            { sx, 0.0f },
            { 0.0f, sy }
        };
        for (int c = 0; c < 4; ++c) {
            float cx = cands[c][0], cy = cands[c][1];
            float prog = cx * sx + cy * sy;
            if (prog > best_prog + 1e-5f && !collides_at(px_ + cx, py_ + cy)) {
                best_prog = prog;
                best_x = px_ + cx;
                best_y = py_ + cy;
            }
        }
        if (best_prog > 0.0f) {
            px_ = best_x;
            py_ = best_y;
        } else {
            break;
        }
    }
}

void UrbzGame::check_auto_doors() {
    if (door_cooldown_ > 0.0f) return;
    // Automatic GBA-style doorway triggers when walking onto exit stairs / mats
    for (const auto& o : objects_) {
        if (o.room_idx != cur_room_ || o.motive_idx != -2 || o.target_room < 0) continue;
        float dx = px_ - o.x;
        float dy = py_ - o.y;
        if (dx * dx + dy * dy < 16.0f * 16.0f) {
            if (cur_room_ == 2 && story_stage_ < 2) {
                // Cris won't let you leave the rooftop until you finish washing windows!
                door_cooldown_ = 1.2f;
                play_sfx(0);
                show_toast("¡Acaba de limpiar las ventanas primero!", 2.2f);
                return;
            }
            play_sfx(1);
            set_room(o.target_room, true);
            return;
        }
    }
}

void UrbzGame::update_nearest_target() {
    nearest_kind_ = 0;
    nearest_idx_ = -1;
    float best_d2 = 52.0f * 52.0f;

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
            if (cur_room_ == 2 && story_stage_ < 2) {
                show_toast("Cris no te deja bajar hasta limpiar las ventanas.", 2.2f);
                return;
            }
            set_room(o.target_room, true);
            return;
        }
        if (o.motive_idx == -3) {
            // Launch the REAL interactive GBA Window-Washing Minigame on King Tower!
            start_window_minigame();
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
        dialog_seq_.clear();
        dialog_seq_idx_ = -1;
        dialog_title_ = o.label;
        dialog_portrait_ = -1;
        const std::string& raw = texts_.get(static_cast<size_t>(o.desc_str_id));
        dialog_text_ = raw.empty() ? "Un objeto auténtico de Miniópolis." : raw;
    } else if (nearest_kind_ == 2 && nearest_idx_ >= 0) {
        auto& npc = npcs_[nearest_idx_];
        vec_to_dir5(npc.x - px_, npc.y - py_, p_dir_, facing_left_);
        vec_to_dir5(px_ - npc.x, py_ - npc.y, npc.dir, npc.flip_x);
        play_sfx(3);

        // If talking to Darius in Urbania Plaza, complete the Rep objective!
        if (npc.name == "Darius" && !goal_met_darius_) {
            goal_met_darius_ = true;
            show_toast("¡Objetivo cumplido: Hablar con Darius!", 2.5f);
        }

        // If talking to Cris Cardo while still on opening shift, show helpful reminder!
        if (npc.name == "Cris Cardo" && story_stage_ == 0 && action_id == 2) {
            start_cris_intro_dialog();
            return;
        }

        dialog_open_ = true;
        dialog_seq_.clear();
        dialog_seq_idx_ = -1;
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

static constexpr int QUIZ_COUNT = 4;

struct QuizDef {
    size_t q_str;
    int num_opts;
    size_t opt_str[4];
    int opt_group[4]; // 0=Macarras, 1=Empollones, 2=Bohemios, 3=Ricachones
};

static const QuizDef QUIZ_DEFS[QUIZ_COUNT] = {
    { 37, 4, { 38, 40, 41, 42 }, { 0, 1, 3, 2 } },
    { 43, 3, { 44, 45, 46,  0 }, { 1, 2, 0, 0 } },
    { 51, 3, { 52, 53, 54,  0 }, { 0, 2, 3, 0 } },
    { 55, 3, { 56, 57, 58,  0 }, { 3, 2, 0, 0 } },
};

static const char* KBD_UPPER[4] = { "ABCDEFGHI", "JKLMNOPQR", "STUVWXYZ ", "a-z  < OK" };
static const char* KBD_LOWER[4] = { "abcdefghi", "jklmnopqr", "stuvwxyz ", "A-Z  < OK" };

void UrbzGame::update(float dt, const InputState& in) {
    if (dt > 0.1f) dt = 0.1f;
    ui_time_ += dt;
    if (fade_timer_ > 0.0f) fade_timer_ = std::max(0.0f, fade_timer_ - dt);
    if (toast_timer_ > 0.0f) toast_timer_ = std::max(0.0f, toast_timer_ - dt);
    if (door_cooldown_ > 0.0f) door_cooldown_ = std::max(0.0f, door_cooldown_ - dt);

    // ------------------------------------------------------------------------
    // 1. INTRO SPLASH (Official EA / Maxis / Griptonite GBA Credits)
    // ------------------------------------------------------------------------
    if (screen_ == GameScreen::INTRO_SPLASH) {
        splash_timer_ += dt;
        if (splash_timer_ >= 5.2f || in.start_pressed || in.action_pressed) {
            if (in.start_pressed || in.action_pressed) play_sfx(0);
            set_screen(GameScreen::TITLE);
        }
        return;
    }

    // ------------------------------------------------------------------------
    // 2. TITLE SCREEN (Pulsa START -> Crear un Urb / Cargar un Urb / Libre)
    // ------------------------------------------------------------------------
    if (screen_ == GameScreen::TITLE) {
        if (!title_menu_open_) {
            if (in.start_pressed || in.action_pressed) {
                play_sfx(1);
                title_menu_open_ = true;
                title_cursor_ = has_save_ ? 1 : 0;
            }
        } else {
            int max_opts = has_save_ ? 3 : 2;
            if (in.up_pressed)   { title_cursor_ = (title_cursor_ + max_opts - 1) % max_opts; play_sfx(0); }
            if (in.down_pressed) { title_cursor_ = (title_cursor_ + 1) % max_opts; play_sfx(0); }
            if (in.cancel_pressed) { title_menu_open_ = false; play_sfx(0); return; }
            if (in.start_pressed || in.action_pressed) {
                play_sfx(1);
                if (title_cursor_ == 0) {
                    set_screen(GameScreen::CREATE_A_BOD);
                } else if (has_save_ && title_cursor_ == 1) {
                    if (load_game()) {
                        set_screen(GameScreen::PLAYING);
                        show_toast("¡Partida cargada!", 2.0f);
                    } else {
                        set_screen(GameScreen::CREATE_A_BOD);
                    }
                } else {
                    // Free exploration sandbox (all 10 rooms unlocked immediately!)
                    populate_rooms();
                    story_stage_ = 2;
                    simoleons_ = 1156;
                    set_room(0, false);
                    set_screen(GameScreen::PLAYING);
                    show_toast("Modo Libre: 10 zonas desbloqueadas", 2.2f);
                }
            }
        }
        return;
    }

    // ------------------------------------------------------------------------
    // 3. CREATE-A-BOD (Authentic 4-Phase GBA Flow!)
    // ------------------------------------------------------------------------
    if (screen_ == GameScreen::CREATE_A_BOD) {
        // Rotate Urb with L/R or gently auto-turn
        static const int DIRS[8] = { 4, 3, 2, 1, 0, 1, 2, 3 };
        static const bool FLIP[8] = { false, false, false, false, false, true, true, true };
        if (in.prev_item) {
            play_sfx(0);
            cab_rot_timer_ = -3.0f;
            static int rot_idx = 0;
            rot_idx = (rot_idx + 7) % 8;
            cab_preview_dir_ = DIRS[rot_idx];
            cab_preview_flip_ = FLIP[rot_idx];
        } else if (in.next_item) {
            play_sfx(0);
            cab_rot_timer_ = -3.0f;
            static int rot_idx = 0;
            rot_idx = (rot_idx + 1) % 8;
            cab_preview_dir_ = DIRS[rot_idx];
            cab_preview_flip_ = FLIP[rot_idx];
        } else {
            cab_rot_timer_ += dt;
            if (cab_rot_timer_ > 1.8f) {
                cab_rot_timer_ = 0.0f;
                int step = (static_cast<int>(ui_time_ / 1.8f)) % 8;
                cab_preview_dir_ = DIRS[step];
                cab_preview_flip_ = FLIP[step];
            }
        }

        // Phase 0: Crea un cuerpo (Género, Color de piel, Tipo de peinado, Color de cabello, Aceptar)
        if (cab_phase_ == 0) {
            if (in.up_pressed)   { cab_cursor_ = (cab_cursor_ + 4) % 5; play_sfx(0); }
            if (in.down_pressed) { cab_cursor_ = (cab_cursor_ + 1) % 5; play_sfx(0); }
            int delta = (in.right_pressed ? 1 : 0) - (in.left_pressed ? 1 : 0);
            if (delta != 0 && cab_cursor_ < 4) {
                play_sfx(0);
                switch (cab_cursor_) {
                    case 0: player_app_.gender = (player_app_.gender + 2 + delta) % 2; break;
                    case 1: player_app_.skin_tone = (player_app_.skin_tone + 4 + delta) % 4; break;
                    case 2: player_app_.hair_style = (player_app_.hair_style + 4 + delta) % 4; break;
                    case 3: player_app_.hair_color = (player_app_.hair_color + 6 + delta) % 6; break;
                    default: break;
                }
            }
            if (in.start_pressed || (in.action_pressed && cab_cursor_ == 4)) {
                play_sfx(1);
                cab_phase_ = 1;
                cab_cursor_ = 0;
            } else if (in.cancel_pressed) {
                play_sfx(0);
                set_screen(GameScreen::TITLE);
            }
            return;
        }

        // Phase 1: Elige la ropa (Estilo 1..6, Camiseta, Pantalones/Falda, Aceptar)
        if (cab_phase_ == 1) {
            if (in.up_pressed)   { cab_cursor_ = (cab_cursor_ + 3) % 4; play_sfx(0); }
            if (in.down_pressed) { cab_cursor_ = (cab_cursor_ + 1) % 4; play_sfx(0); }
            int delta = (in.right_pressed ? 1 : 0) - (in.left_pressed ? 1 : 0);
            if (delta != 0 && cab_cursor_ < 3) {
                play_sfx(0);
                if (cab_cursor_ == 0) {
                    cab_style_ = (cab_style_ + 6 + delta) % 6;
                    static const int PRESET_SHIRT[6] = { 0, 1, 2, 3, 4, 5 };
                    static const int PRESET_PANTS[6] = { 0, 2, 1, 4, 3, 1 };
                    player_app_.shirt_color = PRESET_SHIRT[cab_style_];
                    player_app_.pants_color = PRESET_PANTS[cab_style_];
                } else if (cab_cursor_ == 1) {
                    player_app_.shirt_color = (player_app_.shirt_color + 6 + delta) % 6;
                } else if (cab_cursor_ == 2) {
                    player_app_.pants_color = (player_app_.pants_color + 5 + delta) % 5;
                }
            }
            if (in.start_pressed || (in.action_pressed && cab_cursor_ == 3)) {
                play_sfx(1);
                cab_phase_ = 2;
                quiz_q_ = 0;
                quiz_cursor_ = 0;
                quiz_done_ = false;
                for (int i = 0; i < 4; ++i) quiz_scores_[i] = 0;
            } else if (in.cancel_pressed) {
                play_sfx(0);
                cab_phase_ = 0;
                cab_cursor_ = 0;
            }
            return;
        }

        // Phase 2: Preguntas (Official Rep Group Personality Quiz!)
        if (cab_phase_ == 2) {
            if (quiz_done_) {
                if (in.action_pressed || in.start_pressed) {
                    play_sfx(1);
                    cab_phase_ = 3;
                    kbd_row_ = 0;
                    kbd_col_ = 0;
                    cab_confirm_open_ = false;
                } else if (in.cancel_pressed) {
                    play_sfx(0);
                    quiz_done_ = false;
                    quiz_q_ = 0;
                }
                return;
            }
            const auto& q = QUIZ_DEFS[quiz_q_];
            if (in.up_pressed)   { quiz_cursor_ = (quiz_cursor_ + q.num_opts - 1) % q.num_opts; play_sfx(0); }
            if (in.down_pressed) { quiz_cursor_ = (quiz_cursor_ + 1) % q.num_opts; play_sfx(0); }
            if (in.cancel_pressed) {
                play_sfx(0);
                if (quiz_q_ > 0) { --quiz_q_; quiz_cursor_ = 0; }
                else { cab_phase_ = 1; cab_cursor_ = 0; }
                return;
            }
            if (in.action_pressed || in.start_pressed) {
                play_sfx(1);
                quiz_scores_[q.opt_group[quiz_cursor_]] += 1;
                quiz_q_++;
                quiz_cursor_ = 0;
                if (quiz_q_ >= QUIZ_COUNT) {
                    int best_g = 0;
                    for (int g = 1; g < 4; ++g) {
                        if (quiz_scores_[g] > quiz_scores_[best_g]) best_g = g;
                    }
                    player_app_.rep_group = best_g;
                    quiz_done_ = true;
                }
            }
            return;
        }

        // Phase 3: Ponle nombre al Urb (GBA Virtual Keyboard + Confirmation Dialog!)
        if (cab_phase_ == 3) {
            if (cab_confirm_open_) {
                if (in.up_pressed || in.down_pressed || in.left_pressed || in.right_pressed) {
                    cab_confirm_cursor_ = 1 - cab_confirm_cursor_;
                    play_sfx(0);
                }
                if (in.cancel_pressed) { cab_confirm_open_ = false; play_sfx(0); return; }
                if (in.action_pressed || in.start_pressed) {
                    play_sfx(1);
                    if (cab_confirm_cursor_ == 0) {
                        if (player_app_.name.empty()) player_app_.name = "Urb";
                        set_screen(GameScreen::INTRO_CINEMATIC);
                    } else {
                        cab_confirm_open_ = false;
                    }
                }
                return;
            }

            if (in.up_pressed)    { kbd_row_ = (kbd_row_ + 3) % 4; play_sfx(0); }
            if (in.down_pressed)  { kbd_row_ = (kbd_row_ + 1) % 4; play_sfx(0); }
            if (in.left_pressed)  { kbd_col_ = (kbd_col_ + 8) % 9; play_sfx(0); }
            if (in.right_pressed) { kbd_col_ = (kbd_col_ + 1) % 9; play_sfx(0); }

            if (in.start_pressed) {
                play_sfx(1);
                cab_confirm_open_ = true;
                cab_confirm_cursor_ = 0;
                return;
            }
            if (in.cancel_pressed) {
                play_sfx(0);
                if (!player_app_.name.empty()) {
                    player_app_.name.pop_back();
                } else {
                    cab_phase_ = 2;
                    quiz_done_ = true;
                }
                return;
            }
            if (in.action_pressed) {
                if (kbd_row_ < 3) {
                    char ch = (kbd_lower_ ? KBD_LOWER : KBD_UPPER)[kbd_row_][kbd_col_];
                    if (player_app_.name.size() < 10) {
                        player_app_.name.push_back(ch);
                        play_sfx(0);
                    }
                } else {
                    // Bottom utility row: cols 0..2 = a-z/A-Z, cols 3..5 = Borrar (<), cols 6..8 = OK
                    if (kbd_col_ <= 2) {
                        kbd_lower_ = !kbd_lower_;
                        play_sfx(0);
                    } else if (kbd_col_ <= 5) {
                        if (!player_app_.name.empty()) player_app_.name.pop_back();
                        play_sfx(0);
                    } else {
                        play_sfx(1);
                        cab_confirm_open_ = true;
                        cab_confirm_cursor_ = 0;
                    }
                }
            }
            return;
        }
        return;
    }

    // ------------------------------------------------------------------------
    // 4. INTRO CINEMATIC (Scrolling UP Real King Tower 0x02523CC + ROM strings 15..21!)
    // ------------------------------------------------------------------------
    if (screen_ == GameScreen::INTRO_CINEMATIC) {
        cine_timer_ += dt;
        cine_slide_ = std::min(3, static_cast<int>(cine_timer_ / 3.0f));
        if (cine_timer_ >= 12.0f || in.start_pressed || in.action_pressed) {
            if (in.start_pressed || in.action_pressed) play_sfx(1);
            start_new_story_game();
        }
        return;
    }

    // ------------------------------------------------------------------------
    // 4b. PLAYABLE WINDOW-WASHING MINIGAME (Real ROM Art 0x01DC610 + King Tower 0x02523CC!)
    // ------------------------------------------------------------------------
    if (screen_ == GameScreen::MINIGAME_WINDOWS) {
        if (mg_intro_card_) {
            if (in.action_pressed || in.start_pressed) {
                play_sfx(1);
                mg_intro_card_ = false;
            } else if (in.cancel_pressed) {
                play_sfx(0);
                set_screen(GameScreen::PLAYING);
            }
            return;
        }

        mg_timer_ += dt;
        if (mg_wipe_timer_ > 0.0f) mg_wipe_timer_ = std::max(0.0f, mg_wipe_timer_ - dt);
        mg_scroll_y_ = std::max(0.0f, mg_scroll_y_ - dt * 14.0f);

        // Move Urb left/right along the window-washing scaffold
        float speed = in.run_held ? 210.0f : 148.0f;
        mg_player_x_ = std::clamp(mg_player_x_ + in.move_x * speed * dt, 44.0f, SCREEN_W - 44.0f);

        // Press X / Space to wipe the nearest dirty window smudge!
        if (in.action_pressed) {
            mg_wipe_timer_ = 0.22f;
            play_sfx(0);
            for (auto& sm : mg_smudges_) {
                if (!sm.clean && std::fabs(sm.x - mg_player_x_) < 38.0f) {
                    sm.clean = true;
                    ++mg_cleaned_;
                    play_sfx(2);
                    break;
                }
            }
        }

        // Pigeon drops falling from top of King Tower (dodge them!)
        for (size_t i = 0; i < mg_drops_.size(); ++i) {
            auto& d = mg_drops_[i];
            d.y += d.vy * dt;
            if (d.y > 176.0f && d.y < 214.0f && std::fabs(d.x - mg_player_x_) < 16.0f) {
                ++mg_hits_;
                d.y = -30.0f;
                d.x = 64.0f + std::fmod(mg_timer_ * 173.0f + i * 131.0f, SCREEN_W - 128.0f);
                play_sfx(3);
                show_toast("¡Cuidado con la paloma!", 1.2f);
            } else if (d.y > SCREEN_H + 16.0f) {
                d.y = -24.0f;
                d.x = 64.0f + std::fmod(mg_timer_ * 197.0f + i * 119.0f, SCREEN_W - 128.0f);
            }
        }

        // Complete shift when all 6 panes are clean (or START to finish early)
        if (mg_cleaned_ >= 6 || in.start_pressed) {
            int pay = 60 + std::max(0, (3 - mg_hits_) * 10);
            simoleons_ += pay;
            play_sfx(2);
            goal_washed_ = true;
            screen_ = GameScreen::PLAYING;
            play_bgm(ROOMS_META[cur_room_].bgm_idx);
            if (story_stage_ == 0) {
                story_stage_ = 1;
                start_cris_fired_dialog();
            } else {
                show_toast("¡Ventanas limpias! +$" + std::to_string(pay) + " Simoleons", 2.4f);
            }
        } else if (in.cancel_pressed) {
            play_sfx(0);
            screen_ = GameScreen::PLAYING;
            play_bgm(ROOMS_META[cur_room_].bgm_idx);
        }
        return;
    }

    // ------------------------------------------------------------------------
    // 5. GAMEPLAY
    // ------------------------------------------------------------------------
    if (opening_cutscene_pending_) {
        opening_delay_ -= dt;
        if (opening_delay_ <= 0.0f) {
            opening_cutscene_pending_ = false;
            start_cris_intro_dialog();
        }
    }

    if (in.select_pressed) {
        zoom_2x_ = !zoom_2x_;
        play_sfx(0);
    }

    // Authentic START Pause Menu (Objetivos / Rep / Bolsillos / Ciudad & Guardar)
    if (in.start_pressed && !menu_open_ && !dialog_open_ && !buy_mode_ && !using_object_) {
        start_menu_open_ = !start_menu_open_;
        start_menu_cursor_ = 0;
        play_sfx(0);
        return;
    }
    if (start_menu_open_) {
        if (in.prev_item || in.left_pressed)  { start_menu_tab_ = (start_menu_tab_ + 3) % 4; start_menu_cursor_ = 0; play_sfx(0); }
        if (in.next_item || in.right_pressed) { start_menu_tab_ = (start_menu_tab_ + 1) % 4; start_menu_cursor_ = 0; play_sfx(0); }
        if (in.cancel_pressed) { start_menu_open_ = false; play_sfx(0); return; }

        if (start_menu_tab_ == 3) {
            int n_items = NUM_ROOMS + 2; // 0=Guardar, 1..10=Rooms, 11=Volver al Título
            if (in.up_pressed)   { start_menu_cursor_ = (start_menu_cursor_ + n_items - 1) % n_items; play_sfx(0); }
            if (in.down_pressed) { start_menu_cursor_ = (start_menu_cursor_ + 1) % n_items; play_sfx(0); }
            if (in.action_pressed) {
                if (start_menu_cursor_ == 0) {
                    if (save_game()) {
                        has_save_ = true;
                        play_sfx(1);
                        start_menu_open_ = false;
                        show_toast("¡Partida guardada!", 2.0f);
                    }
                } else if (start_menu_cursor_ >= 1 && start_menu_cursor_ <= NUM_ROOMS) {
                    int target = start_menu_cursor_ - 1;
                    if (story_stage_ < 2 && target != 2) {
                        play_sfx(0);
                        show_toast("Termina primero tu turno en la Azotea.", 2.0f);
                    } else {
                        play_sfx(1);
                        start_menu_open_ = false;
                        set_room(target, true);
                    }
                } else {
                    play_sfx(0);
                    start_menu_open_ = false;
                    set_screen(GameScreen::TITLE);
                }
            }
        }
        return;
    }

    // L / R quick travel across unlocked rooms (free once past opening shift!)
    if (!menu_open_ && !dialog_open_ && !buy_mode_ && !using_object_) {
        if (in.prev_item || in.next_item) {
            if (story_stage_ < 2) {
                play_sfx(0);
                show_toast("Limpia las ventanas primero (o pulsa START).", 2.0f);
            } else {
                play_sfx(0);
                int dir = in.next_item ? 1 : (NUM_ROOMS - 1);
                set_room((cur_room_ + dir) % NUM_ROOMS, true);
                return;
            }
        }
    }

    // In-game clock & gentle motive decay
    game_minutes_ += dt * 1.4f;
    if (game_minutes_ >= 24.0f * 60.0f) game_minutes_ -= 24.0f * 60.0f;
    const float decay[8] = { 0.0020f, 0.0013f, 0.0016f, 0.0014f, 0.0011f, 0.0021f, 0.0014f, 0.0003f };
    for (int i = 0; i < 8; ++i) motives_[i] = std::max(0.05f, motives_[i] - decay[i] * dt);

    // Interactive Dialogue & Branching Choices (faithful GBA conversation tree!)
    if (dialog_open_) {
        bool has_choices = (dialog_seq_idx_ >= 0 && dialog_seq_idx_ < static_cast<int>(dialog_seq_.size()) &&
                            !dialog_seq_[dialog_seq_idx_].opt_a.empty());
        if (has_choices) {
            if (in.up_pressed || in.down_pressed) {
                dialog_choice_cursor_ = 1 - dialog_choice_cursor_;
                play_sfx(0);
            }
        }
        if (in.action_pressed || (!has_choices && in.cancel_pressed)) {
            if (dialog_seq_idx_ >= 0 && dialog_seq_idx_ < static_cast<int>(dialog_seq_.size())) {
                const auto& cur_step = dialog_seq_[dialog_seq_idx_];
                int next_idx = has_choices
                    ? (dialog_choice_cursor_ == 0 ? cur_step.next_a : cur_step.next_b)
                    : cur_step.next_a;
                if (next_idx == -1) next_idx = dialog_seq_idx_ + 1;
                if (next_idx >= 0 && next_idx < static_cast<int>(dialog_seq_.size())) {
                    dialog_seq_idx_ = next_idx;
                    dialog_choice_cursor_ = 0;
                    dialog_title_ = dialog_seq_[next_idx].speaker;
                    dialog_portrait_ = dialog_seq_[next_idx].portrait;
                    dialog_text_ = dialog_seq_[next_idx].text;
                    play_sfx(3);
                } else {
                    int ev = dialog_on_finish_event_;
                    dialog_open_ = false;
                    dialog_seq_.clear();
                    dialog_seq_idx_ = -1;
                    dialog_on_finish_event_ = 0;
                    play_sfx(0);
                    if (ev == 1) {
                        show_toast("Objetivo: Ve al cartel azul y limpia las ventanas.", 3.0f);
                    } else if (ev == 2) {
                        story_stage_ = 2;
                        save_game();
                        has_save_ = true;
                        show_toast("¡Ático y Miniópolis desbloqueados! [START] Objetivos", 3.2f);
                    }
                }
            } else {
                dialog_open_ = false;
                play_sfx(0);
            }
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

    // Timed object interaction (with real GBA vertical progress bar!)
    if (using_object_) {
        use_progress_ += dt / use_duration_;
        if (use_progress_ >= 1.0f || in.cancel_pressed) {
            if (use_progress_ >= 1.0f && active_obj_idx_ >= 0 && active_obj_idx_ < static_cast<int>(objects_.size())) {
                const auto& o = objects_[active_obj_idx_];
                if (o.motive_idx == -3) {
                    // Window-washing job on King Tower Rooftop!
                    simoleons_ += 60;
                    play_sfx(2);
                    goal_washed_ = true;
                    using_object_ = false;
                    active_obj_idx_ = -1;
                    use_progress_ = 0.0f;
                    if (story_stage_ == 0) {
                        story_stage_ = 1;
                        start_cris_fired_dialog();
                    } else {
                        show_toast("¡Turno completado! +$60 Simoleons", 2.0f);
                    }
                    return;
                }
                if (o.motive_idx >= 0 && o.motive_idx < 8) {
                    motives_[o.motive_idx] = std::min(1.0f, motives_[o.motive_idx] + o.motive_gain);
                    if (o.motive_idx == 0 && !goal_ate_) {
                        goal_ate_ = true;
                        show_toast("¡Objetivo cumplido: Comer algo!", 2.2f);
                    } else if (o.motive_idx == 1 && !goal_showered_) {
                        goal_showered_ = true;
                        show_toast("¡Objetivo cumplido: Ducharse en el Ático!", 2.2f);
                    }
                }
                if (cur_room_ == 1 && o.label == "Ordenador recepción") {
                    simoleons_ += 45;
                    play_sfx(2);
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

    // Buy mode (Ático & Dúplex)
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
            if (cur_room_data_.is_walkable_point(drop_x, drop_y)) {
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

    // GBA-Faithful Isometric Movement + Sprint + Stairs + 2:1 Sub-pixel Wall Sliding
    on_stairs_ = cur_room_data_.is_stairs_at(px_, py_);
    float mag = std::sqrt(in.move_x * in.move_x + in.move_y * in.move_y);
    float target_vx = 0.0f, target_vy = 0.0f;
    running_ = false;

    if (mag > 0.12f) {
        float nx = in.move_x / std::max(1.0f, mag);
        float ny = in.move_y / std::max(1.0f, mag);
        float speed_mul = 1.0f;
        if (in.run_held && !on_stairs_) {
            speed_mul = 1.42f;
            running_ = true;
        }
        if (on_stairs_) speed_mul *= 0.74f;
        target_vx = nx * 82.0f * speed_mul;
        target_vy = ny * 48.0f * speed_mul;
        vec_to_dir5(nx, ny, p_dir_, facing_left_);
        moving_ = true;
    } else {
        moving_ = false;
    }

    float accel = moving_ ? 20.0f : 22.0f;
    p_vx_ += (target_vx - p_vx_) * std::min(1.0f, accel * dt);
    p_vy_ += (target_vy - p_vy_) * std::min(1.0f, accel * dt);

    float old_x = px_, old_y = py_;
    move_player_with_sliding(p_vx_ * dt, p_vy_ * dt);
    float moved = std::sqrt((px_ - old_x) * (px_ - old_x) + (py_ - old_y) * (py_ - old_y));

    // Distance-synced 12-frame walk cycle (ZERO foot sliding on floor!)
    if (moved > 0.08f) {
        walk_dist_ += moved;
        anim_frame_ = static_cast<int>(walk_dist_ / 5.2f) % 12;
    } else if (!moving_) {
        walk_dist_ = 0.0f;
        anim_frame_ = 0;
    }

    check_auto_doors();

    for (auto& n : npcs_) {
        if (n.room_idx != cur_room_) continue;
        n.timer += dt;
        if (n.timer > 2.6f) {
            n.timer = 0.0f;
            float dx = px_ - n.x, dy = py_ - n.y;
            if (dx * dx + dy * dy < 115.0f * 115.0f) vec_to_dir5(dx, dy, n.dir, n.flip_x);
        }
    }

    update_nearest_target();
    if (in.action_pressed && nearest_kind_ != 0) open_interaction_menu();

    // Smooth GBA camera with subtle directional lookahead, clamped cleanly to room bounds
    const auto& meta = ROOMS_META[cur_room_];
    int vw = zoom_2x_ ? (SCREEN_W / 2) : SCREEN_W;
    int vh = zoom_2x_ ? (VIEW_H / 2) : VIEW_H;
    float look_x = p_vx_ * 0.14f;
    float look_y = p_vy_ * 0.14f;
    float target_cx = (px_ + look_x) - vw * 0.5f;
    float target_cy = (py_ - 16.0f + look_y) - vh * 0.5f;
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
    cam_x_ += (target_cx - cam_x_) * std::min(1.0f, dt * 8.5f);
    cam_y_ += (target_cy - cam_y_) * std::min(1.0f, dt * 8.5f);
}

// ============================================================================
// Drawing Primitives (including authentic GBA elliptical character shadow!)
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

void UrbzGame::draw_shadow_buf(uint32_t* fb, int fbw, int fbh, int cx, int cy, int rx, int ry) {
    if (rx <= 0 || ry <= 0) return;
    int y0 = std::max(0, cy - ry), y1 = std::min(fbh - 1, cy + ry);
    int x0 = std::max(0, cx - rx), x1 = std::min(fbw - 1, cx + rx);
    int rx2 = rx * rx, ry2 = ry * ry, r2 = rx2 * ry2;
    for (int py = y0; py <= y1; ++py) {
        int dy = py - cy;
        int dy2 = dy * dy * rx2;
        uint32_t* row = fb + py * fbw;
        for (int px = x0; px <= x1; ++px) {
            int dx = px - cx;
            if (dx * dx * ry2 + dy2 <= r2) {
                uint32_t d = row[px];
                // Authentic translucent dark GBA ground shadow (~48% darken)
                uint32_t r = ((d & 0xFF) * 132) >> 8;
                uint32_t g = (((d >> 8) & 0xFF) * 124) >> 8;
                uint32_t b = (((d >> 16) & 0xFF) * 140) >> 8;
                row[px] = 0xFF000000u | (b << 16) | (g << 8) | r;
            }
        }
    }
}

void UrbzGame::draw_sprite_buf(uint32_t* fb, int fbw, int fbh, const Sprite& spr, int x, int y,
                               bool flip_x, int scale) {
    if (spr.pixels.empty() || scale < 1) return;
    int dx0 = x - (flip_x ? (spr.width - 1 - spr.pivot_x) : spr.pivot_x) * scale;
    int dy0 = y - spr.pivot_y * scale;
    if (dx0 >= fbw || dy0 >= fbh || dx0 + spr.width * scale <= 0 || dy0 + spr.height * scale <= 0) return;

    if (scale == 1 && !flip_x) {
        int sy0 = std::max(0, -dy0);
        int sy1 = std::min(spr.height, fbh - dy0);
        int sx0 = std::max(0, -dx0);
        int sx1 = std::min(spr.width, fbw - dx0);
        for (int sy = sy0; sy < sy1; ++sy) {
            const uint32_t* srow = spr.pixels.data() + sy * spr.width;
            uint32_t* drow = fb + (dy0 + sy) * fbw + dx0;
            for (int sx = sx0; sx < sx1; ++sx) {
                uint32_t c = srow[sx];
                if (c & 0x80000000u) drow[sx] = c;
            }
        }
        return;
    }
    if (scale == 2 && !flip_x) {
        for (int sy = 0; sy < spr.height; ++sy) {
            int py0 = dy0 + sy * 2;
            if (py0 + 1 < 0 || py0 >= fbh) continue;
            const uint32_t* srow = spr.pixels.data() + sy * spr.width;
            uint32_t* drow0 = (py0 >= 0) ? (fb + py0 * fbw) : nullptr;
            uint32_t* drow1 = (py0 + 1 < fbh) ? (fb + (py0 + 1) * fbw) : nullptr;
            for (int sx = 0; sx < spr.width; ++sx) {
                uint32_t c = srow[sx];
                if (!(c & 0x80000000u)) continue;
                int px0 = dx0 + sx * 2;
                if (px0 >= 0 && px0 + 1 < fbw) {
                    if (drow0) { drow0[px0] = c; drow0[px0 + 1] = c; }
                    if (drow1) { drow1[px0] = c; drow1[px0 + 1] = c; }
                } else {
                    if (px0 >= 0 && px0 < fbw) {
                        if (drow0) drow0[px0] = c;
                        if (drow1) drow1[px0] = c;
                    }
                    if (px0 + 1 >= 0 && px0 + 1 < fbw) {
                        if (drow0) drow0[px0 + 1] = c;
                        if (drow1) drow1[px0 + 1] = c;
                    }
                }
            }
        }
        return;
    }

    for (int sy = 0; sy < spr.height; ++sy) {
        const uint32_t* srow = spr.pixels.data() + sy * spr.width;
        for (int sx = 0; sx < spr.width; ++sx) {
            uint32_t c = srow[flip_x ? (spr.width - 1 - sx) : sx];
            if (!(c & 0x80000000u)) continue;
            for (int oy = 0; oy < scale; ++oy) {
                int py = dy0 + sy * scale + oy;
                if (py < 0 || py >= fbh) continue;
                uint32_t* drow = fb + py * fbw;
                for (int ox = 0; ox < scale; ++ox) {
                    int px = dx0 + sx * scale + ox;
                    if (px >= 0 && px < fbw) drow[px] = c;
                }
            }
        }
    }
}

void UrbzGame::draw_indexed_buf(uint32_t* fb, int fbw, int fbh, const IndexedSprite& spr,
                                const std::array<uint32_t, 16>& pal, int x, int y,
                                bool flip_x, int scale) {
    if (spr.indices.empty() || scale < 1) return;
    int dx0 = x - (flip_x ? (spr.width - 1 - spr.pivot_x) : spr.pivot_x) * scale;
    int dy0 = y - spr.pivot_y * scale;
    for (int sy = 0; sy < spr.height; ++sy) {
        const uint8_t* srow = spr.indices.data() + sy * spr.width;
        for (int sx = 0; sx < spr.width; ++sx) {
            uint8_t idx = srow[flip_x ? (spr.width - 1 - sx) : sx];
            if (idx == 0 || idx >= 16) continue;
            uint32_t c = pal[idx];
            if ((c >> 24) < 128) continue;
            for (int oy = 0; oy < scale; ++oy) {
                int py = dy0 + sy * scale + oy;
                if (py < 0 || py >= fbh) continue;
                uint32_t* drow = fb + py * fbw;
                for (int ox = 0; ox < scale; ++ox) {
                    int px = dx0 + sx * scale + ox;
                    if (px >= 0 && px < fbw) drow[px] = c;
                }
            }
        }
    }
}

void UrbzGame::draw_urb_buf(uint32_t* fb, int fbw, int fbh, const UrbAppearance& app, int dir, bool flip_x,
                            int anim_mode, int frame, int sx, int sy, int scale, bool with_shadow) {
    if (with_shadow) {
        draw_shadow_buf(fb, fbw, fbh, sx, sy + 1 * scale, 8 * scale, 4 * scale);
    }
    int g = std::clamp<int>(app.gender, 0, 1);
    int h = std::clamp<int>(app.hair_style, 0, 3);
    int d = std::clamp<int>(dir, 0, 4);
    const auto& gs = genders_[g];

    std::array<uint32_t, 16> body_pal{}, head_pal{};
    build_character_palettes(app, body_pal, head_pal);

    const IndexedSprite* body = &gs.body_idle[d];
    const IndexedSprite* head = &gs.head_idle[h][d];
    if (anim_mode == 1 && !gs.body_walk[d].empty()) {
        int fi = frame % static_cast<int>(gs.body_walk[d].size());
        body = &gs.body_walk[d][fi];
        if (!gs.head_walk[h][d].empty()) head = &gs.head_walk[h][d][fi % gs.head_walk[h][d].size()];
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
    if (font.widths.empty() || font.data.empty()) return;
    auto codes = utf8_to_gba_codes(utf8);
    int cx = x, cy = y;
    const int line_h = (font.height + 2) * scale;
    const uint32_t shadow_col = abgr(18, 8, 28);

    for (size_t idx = 0; idx < codes.size(); ++idx) {
        uint8_t code = codes[idx];
        if (code == '\n') { cx = x; cy += line_h; continue; }
        if (code < font.first || code > font.last) continue;

        if (max_w > 0 && code == ' ') {
            int next_w = 0;
            for (size_t j = idx + 1; j < codes.size() && codes[j] != ' ' && codes[j] != '\n'; ++j) {
                if (codes[j] >= font.first && codes[j] <= font.last) {
                    next_w += font.widths[codes[j] - font.first] * scale;
                }
            }
            if (cx + font.widths[code - font.first] * scale + next_w > x + max_w) {
                cx = x; cy += line_h;
                continue;
            }
        }

        int gi = code - font.first;
        int gw = font.widths[gi];
        int off = font.offsets[gi];

        for (int col = 0; col < gw; ++col) {
            for (int row = 0; row < font.height; ++row) {
                int ni = col * font.height + row;
                int bi = off + (ni >> 1);
                if (bi >= static_cast<int>(font.data.size())) break;
                uint8_t b = font.data[bi];
                uint8_t nib = (ni & 1) ? ((b >> 4) & 0xF) : (b & 0xF);
                if (nib == 0) continue;
                uint32_t col_px = (nib == 1) ? fg_abgr : shadow_col;
                for (int oy = 0; oy < scale; ++oy) {
                    int py = cy + row * scale + oy;
                    if (py < 0 || py >= fbh) continue;
                    uint32_t* drow = fb + py * fbw;
                    for (int ox = 0; ox < scale; ++ox) {
                        int px = cx + col * scale + ox;
                        if (px >= 0 && px < fbw) drow[px] = col_px;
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
// Screen 0: 100% REAL GBA ROM Boot Splashes (EA GAMES 0x1E9C92C -> MAXIS 0x1E9F678!)
// ============================================================================

static void blit_240x160_to_480x272(uint32_t* fb, const Sprite& img) {
    std::fill(fb, fb + SCREEN_W * SCREEN_H, 0xFF000000u);
    if (img.pixels.empty() || img.width <= 0 || img.height <= 0) return;
    // Scale 240x160 cleanly into centered 408x272 (exact 3:2 GBA aspect ratio, zero distortion!)
    constexpr int DST_W = 408;
    constexpr int DST_X = (SCREEN_W - DST_W) / 2;
    for (int dy = 0; dy < SCREEN_H; ++dy) {
        int sy = (dy * img.height) / SCREEN_H;
        const uint32_t* srow = img.pixels.data() + sy * img.width;
        uint32_t* drow = fb + dy * SCREEN_W + DST_X;
        for (int dx = 0; dx < DST_W; ++dx) {
            drow[dx] = srow[(dx * img.width) / DST_W];
        }
    }
}

void UrbzGame::render_intro_splash(uint32_t* fb) {
    const Sprite& img = (splash_timer_ < 2.6f) ? ui_splash_ea_ : ui_splash_maxis_;
    blit_240x160_to_480x272(fb, img);

    // Smooth GBA-authentic fade-in / fade-out between EA GAMES and MAXIS
    float local_t = std::fmod(splash_timer_, 2.6f);
    float fade = 0.0f;
    if (local_t < 0.30f) fade = 1.0f - (local_t / 0.30f);
    else if (local_t > 2.25f) fade = (local_t - 2.25f) / 0.35f;
    if (fade > 0.01f) {
        draw_rect_alpha_buf(fb, SCREEN_W, SCREEN_H, 0, 0, SCREEN_W, SCREEN_H,
                            abgr(0, 0, 0, static_cast<uint8_t>(std::clamp(fade, 0.0f, 1.0f) * 255.0f)));
    }
}

// ============================================================================
// Screen 1: Real ROM Title Screen + Authentic GBA Main Menu
// ============================================================================

void UrbzGame::render_title(uint32_t* fb) {
    std::fill(gba_fb_.begin(), gba_fb_.end(), 0xFF000000u);
    draw_sprite_buf(gba_fb_.data(), GBA_W, GBA_H, ui_title_bg_, 0, 0);

    int st_fr = static_cast<int>(ui_time_ * 12.0f) % 5;
    draw_sprite_buf(gba_fb_.data(), GBA_W, GBA_H, ui_title_static_[st_fr], 8, 8);
    draw_sprite_buf(gba_fb_.data(), GBA_W, GBA_H, ui_title_logo_es_, 8, 8);

    if (!title_menu_open_ && std::fmod(ui_time_, 0.95f) < 0.62f) {
        std::string prompt = texts_.get(27);
        if (prompt.empty()) prompt = "Pulsa START";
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

    if (title_menu_open_) {
        std::vector<std::string> opts;
        opts.push_back(texts_.get(28).empty() ? "Crear un Urb" : texts_.get(28));
        if (has_save_) opts.push_back(texts_.get(29).empty() ? "Cargar un Urb" : texts_.get(29));
        opts.push_back("Modo Libre (10 Zonas)");

        int mw = 196, mh = 18 + static_cast<int>(opts.size()) * 24;
        int mx = 22, my = 142;
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, mx - 2, my - 2, mw + 4, mh + 4, abgr(32, 10, 52));
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, mx, my, mw, mh, abgr(162, 102, 208));
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, mx + 3, my + 3, mw - 6, mh - 6, abgr(62, 20, 96));

        for (size_t i = 0; i < opts.size(); ++i) {
            int oy = my + 9 + static_cast<int>(i) * 24;
            bool sel = (static_cast<int>(i) == title_cursor_);
            draw_rect_buf(fb, SCREEN_W, SCREEN_H, mx + 8, oy, mw - 16, 19,
                          sel ? abgr(168, 44, 255) : abgr(48, 16, 76));
            int tw = font_ui_.measure(opts[i], 1);
            draw_gba_text(fb, SCREEN_W, SCREEN_H, font_ui_, mx + (mw - tw) / 2, oy + 4, opts[i],
                          sel ? abgr(255, 248, 128) : abgr(255, 255, 255), 1);
        }
    }

    std::string copy = "(c) 2004 Electronic Arts Inc. - Port PSP";
    int cw = font_hud_.measure(copy, 1);
    draw_gba_text(fb, SCREEN_W, SCREEN_H, font_hud_, (SCREEN_W - cw) / 2, 256, copy, abgr(236, 232, 248), 1);
}

// ============================================================================
// Screen 2: Real ROM Create-a-Bod (All 4 Authentic GBA Phases!)
// ============================================================================

void UrbzGame::render_create_a_bod(uint32_t* fb) {
    int scroll = static_cast<int>(ui_time_ * 16.0f);

    // 1. Scrolling blue Urb silhouette wallpaper (0x1E8516C) across full 480x272 + 240x160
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

    // Phases 0 & 1 use the exact GBA 240x160 purple frame (create_frame.utex) with live 2x Urb + real shadow!
    if (cab_phase_ == 0 || cab_phase_ == 1) {
        int bob = (static_cast<int>(ui_time_ * 2.5f) % 2);
        draw_urb_buf(gba_fb_.data(), GBA_W, GBA_H, player_app_, cab_preview_dir_, cab_preview_flip_,
                     0, 0, 183, 134 - bob, 2, true);
        draw_sprite_buf(gba_fb_.data(), GBA_W, GBA_H, ui_create_frame_, 0, 0);

        std::string hdr = (cab_phase_ == 0) ? texts_.get(3732) : texts_.get(3738);
        if (hdr.empty()) hdr = (cab_phase_ == 0) ? "Crea un cuerpo" : "Elige la ropa";
        draw_gba_text(gba_fb_.data(), GBA_W, GBA_H, font_ui_, 63 - font_ui_.measure(hdr) / 2, 9, hdr, abgr(255, 255, 255));
        draw_gba_text(gba_fb_.data(), GBA_W, GBA_H, font_ui_, 180 - font_ui_.measure(player_app_.name) / 2, 9, player_app_.name, abgr(255, 255, 255));

        if (cab_phase_ == 0) {
            static const char* GENDER_N[2] = { "Chico", "Chica" };
            static const char* SKIN_N[4]   = { "Clara", "Media", "Canela", "Oscura" };
            static const char* HAIR_N[4]   = { "Clásico", "Rapado", "Urbano", "Largo" };
            static const char* HCOL_N[6]   = { "Castaño", "Rubio", "Pelirrojo", "Negro", "Azul", "Rosa" };
            std::string labels[4] = {
                std::string("Género: ") + GENDER_N[player_app_.gender],
                std::string("Piel: ")   + SKIN_N[player_app_.skin_tone],
                std::string("Pelo: ")   + HAIR_N[player_app_.hair_style],
                std::string("Color: ")  + HCOL_N[player_app_.hair_color],
            };
            for (int i = 0; i < 4; ++i) {
                int by = 43 + i * 24;
                bool active = (cab_cursor_ == i);
                if (active) draw_sprite_buf(gba_fb_.data(), GBA_W, GBA_H, ui_create_sel_bar_, 8, by - 1);
                int tw = font_ui_.measure(labels[i]);
                draw_gba_text(gba_fb_.data(), GBA_W, GBA_H, font_ui_, 64 - tw / 2, by + 2, labels[i],
                              active ? abgr(255, 248, 128) : abgr(255, 255, 255));
            }
        } else {
            static const char* SHIRT_N[6] = { "Verde", "Roja", "Azul", "Morada", "Naranja", "Blanca" };
            static const char* PANTS_N[5] = { "Marrón", "Vaquero", "Negro", "Beige", "Burdeos" };
            std::string labels[3] = {
                texts_.get(3739 + cab_style_),
                std::string("Camisa: ") + SHIRT_N[player_app_.shirt_color],
                std::string(player_app_.gender == 0 ? "Pantalón: " : "Falda: ") + PANTS_N[player_app_.pants_color],
            };
            for (int i = 0; i < 3; ++i) {
                int by = 43 + i * 24;
                bool active = (cab_cursor_ == i);
                if (active) draw_sprite_buf(gba_fb_.data(), GBA_W, GBA_H, ui_create_sel_bar_, 8, by - 1);
                int tw = font_ui_.measure(labels[i]);
                draw_gba_text(gba_fb_.data(), GBA_W, GBA_H, font_ui_, 64 - tw / 2, by + 2, labels[i],
                              active ? abgr(255, 248, 128) : abgr(255, 255, 255));
            }
        }

        int ok_idx = (cab_phase_ == 0) ? 4 : 3;
        draw_sprite_buf(gba_fb_.data(), GBA_W, GBA_H, ui_btn_a_, 14, 137);
        bool ok_active = (cab_cursor_ == ok_idx);
        if (ok_active) draw_rect_buf(gba_fb_.data(), GBA_W, GBA_H, 34, 138, 66, 14, abgr(168, 44, 255));
        std::string ok_lbl = texts_.get(3737).empty() ? "Aceptar" : texts_.get(3737);
        draw_gba_text(gba_fb_.data(), GBA_W, GBA_H, font_ui_, 38, 140, ok_lbl,
                      ok_active ? abgr(255, 248, 128) : abgr(255, 255, 255));

        // Blit 240x160 centered onto 480x272
        constexpr int DST_W = 408;
        constexpr int DST_X = (SCREEN_W - DST_W) / 2;
        for (int dy = 0; dy < SCREEN_H; ++dy) {
            int sy = (dy * GBA_H) / SCREEN_H;
            const uint32_t* srow = gba_fb_.data() + sy * GBA_W;
            uint32_t* drow = fb + dy * SCREEN_W + DST_X;
            for (int dx = 0; dx < DST_W; ++dx) drow[dx] = srow[(dx * GBA_W) / DST_W];
        }
        return;
    }

    // Phase 2: Preguntas (Authentic GBA Rep Group Personality Quiz!)
    if (cab_phase_ == 2) {
        int bx = 24, by = 18, bw = SCREEN_W - 48, bh = SCREEN_H - 36;
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, bx - 2, by - 2, bw + 4, bh + 4, abgr(32, 10, 52));
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, bx, by, bw, bh, abgr(164, 104, 210));
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, bx + 4, by + 4, bw - 8, bh - 8, abgr(58, 18, 92));

        // Header bar
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, bx + 8, by + 8, bw - 16, 22, abgr(112, 52, 162));
        std::string title = quiz_done_ ? "Grupo Rep" : (texts_.get(3753) + " (" + std::to_string(quiz_q_ + 1) + "/4)");
        draw_gba_text(fb, SCREEN_W, SCREEN_H, font_ui_, bx + (bw - font_ui_.measure(title)) / 2, by + 13, title, abgr(255, 238, 112));

        if (!quiz_done_) {
            const auto& q = QUIZ_DEFS[quiz_q_];
            std::string qtxt = texts_.get(q.q_str);
            draw_gba_text(fb, SCREEN_W, SCREEN_H, font_ui_, bx + 16, by + 40, qtxt, abgr(255, 255, 255), 1, bw - 32);

            for (int i = 0; i < q.num_opts; ++i) {
                int oy = by + 96 + i * 28;
                bool sel = (i == quiz_cursor_);
                draw_rect_buf(fb, SCREEN_W, SCREEN_H, bx + 16, oy, bw - 32, 22,
                              sel ? abgr(168, 44, 255) : abgr(42, 14, 68));
                size_t sid = q.opt_str[i];
                if (quiz_q_ == 0 && i == 0 && player_app_.gender == 1) sid = 39; // "La reina de Miniópolis"
                std::string opt = texts_.get(sid);
                draw_gba_text(fb, SCREEN_W, SCREEN_H, font_ui_, bx + 26, oy + 5, opt,
                              sel ? abgr(255, 248, 128) : abgr(240, 236, 250), 1);
            }
        } else {
            // Show Rep Group Result + live Urb preview!
            draw_urb_buf(fb, SCREEN_W, SCREEN_H, player_app_, cab_preview_dir_, cab_preview_flip_,
                         0, 0, bx + bw - 74, by + 184, 2, true);
            std::string lbl = texts_.get(3754).empty() ? "Tu Grupo Rep es" : texts_.get(3754);
            draw_gba_text(fb, SCREEN_W, SCREEN_H, font_ui_, bx + 24, by + 64, lbl + ":", abgr(236, 224, 255), 1);
            std::string grp = rep_group_name(player_app_.rep_group);
            draw_gba_text(fb, SCREEN_W, SCREEN_H, font_big_, bx + 24, by + 90, grp, abgr(255, 236, 92), 1);

            static const char* GRP_DESC[4] = {
                "Los reyes de la calle, el estilo urbano y las motos.",
                "Mentes brillantes de la tecnología y la ciencia.",
                "Almas creativas de la música, el arte y el café.",
                "Amantes del lujo, las fiestas VIP y los Simoleons.",
            };
            draw_gba_text(fb, SCREEN_W, SCREEN_H, font_hud_, bx + 24, by + 126,
                          GRP_DESC[player_app_.rep_group], abgr(220, 210, 240), 1, bw - 160);

            draw_sprite_buf(fb, SCREEN_W, SCREEN_H, ui_btn_a_, bx + 24, by + bh - 34);
            draw_gba_text(fb, SCREEN_W, SCREEN_H, font_ui_, bx + 44, by + bh - 31, "Continuar", abgr(255, 248, 128));
        }
        return;
    }

    // Phase 3: Ponle nombre al Urb (Authentic GBA Virtual Keyboard + Confirmation!)
    int bx = 22, by = 14, bw = SCREEN_W - 44, bh = SCREEN_H - 28;
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, bx - 2, by - 2, bw + 4, bh + 4, abgr(32, 10, 52));
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, bx, by, bw, bh, abgr(164, 104, 210));
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, bx + 4, by + 4, bw - 8, bh - 8, abgr(58, 18, 92));

    std::string hdr = texts_.get(3758).empty() ? "Ponle nombre al Urb" : texts_.get(3758);
    draw_gba_text(fb, SCREEN_W, SCREEN_H, font_ui_, bx + 16, by + 12, hdr, abgr(255, 236, 108));

    // Name input box
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, bx + 16, by + 30, 244, 24, abgr(34, 12, 54));
    std::string shown = player_app_.name + (std::fmod(ui_time_, 0.8f) < 0.4f ? "_" : "");
    draw_gba_text(fb, SCREEN_W, SCREEN_H, font_big_, bx + 24, by + 34, shown, abgr(255, 255, 255));

    // Urb preview on the right with ground shadow
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, bx + 286, by + 30, 130, 174, abgr(30, 26, 78));
    draw_urb_buf(fb, SCREEN_W, SCREEN_H, player_app_, cab_preview_dir_, cab_preview_flip_,
                 0, 0, bx + 351, by + 178, 2, true);
    draw_gba_text(fb, SCREEN_W, SCREEN_H, font_hud_, bx + 300, by + 208,
                  std::string("Rep: ") + rep_group_name(player_app_.rep_group), abgr(220, 200, 255));

    // 4x9 GBA Virtual Keyboard
    const char** rows = kbd_lower_ ? KBD_LOWER : KBD_UPPER;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 9; ++c) {
            int kx = bx + 16 + c * 28;
            int ky = by + 66 + r * 30;
            bool sel = (!cab_confirm_open_ && r == kbd_row_ && c == kbd_col_);
            if (r < 3) {
                draw_rect_buf(fb, SCREEN_W, SCREEN_H, kx, ky, 24, 24,
                              sel ? abgr(178, 52, 255) : abgr(88, 36, 132));
                char buf[2] = { rows[r][c], '\0' };
                draw_gba_text(fb, SCREEN_W, SCREEN_H, font_ui_, kx + 8, ky + 6, buf,
                              sel ? abgr(255, 248, 128) : abgr(255, 255, 255));
            }
        }
    }
    // Bottom utility buttons: a-z/A-Z, Borrar, OK
    const char* util_lbl[3] = { kbd_lower_ ? "MAY" : "min", "Borrar", "OK" };
    for (int u = 0; u < 3; ++u) {
        int ux = bx + 16 + u * 84;
        int uy = by + 66 + 3 * 30;
        bool sel = (!cab_confirm_open_ && kbd_row_ == 3 && (kbd_col_ / 3) == u);
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, ux, uy, 80, 24,
                      sel ? abgr(178, 52, 255) : abgr(88, 36, 132));
        int tw = font_ui_.measure(util_lbl[u]);
        draw_gba_text(fb, SCREEN_W, SCREEN_H, font_ui_, ux + (80 - tw) / 2, uy + 6, util_lbl[u],
                      sel ? abgr(255, 248, 128) : abgr(255, 255, 255));
    }

    draw_gba_text(fb, SCREEN_W, SCREEN_H, font_hud_, bx + 16, by + bh - 22,
                  "[X/Esp] Letra  [O/Esc] Borrar  [START] Listo", abgr(220, 200, 255));

    // Confirmation dialog ("¿Seguro que quieres este Urb? Sí / No")
    if (cab_confirm_open_) {
        int cx = 100, cy = 86, cw = 280, ch = 96;
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, cx - 2, cy - 2, cw + 4, ch + 4, abgr(24, 8, 40));
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, cx, cy, cw, ch, abgr(172, 114, 218));
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, cx + 4, cy + 4, cw - 8, ch - 8, abgr(62, 20, 96));
        std::string ask = texts_.get(3755).empty() ? "¿Seguro que quieres este Urb?" : texts_.get(3755);
        draw_gba_text(fb, SCREEN_W, SCREEN_H, font_ui_, cx + (cw - font_ui_.measure(ask)) / 2, cy + 18, ask, abgr(255, 255, 255));

        const char* yn[2] = { "Sí", "No" };
        for (int i = 0; i < 2; ++i) {
            int ox = cx + 44 + i * 108;
            bool sel = (cab_confirm_cursor_ == i);
            draw_rect_buf(fb, SCREEN_W, SCREEN_H, ox, cy + 52, 84, 24, sel ? abgr(168, 44, 255) : abgr(42, 14, 68));
            draw_gba_text(fb, SCREEN_W, SCREEN_H, font_ui_, ox + (84 - font_ui_.measure(yn[i])) / 2, cy + 58, yn[i],
                          sel ? abgr(255, 248, 128) : abgr(255, 255, 255));
        }
    }
}

// ============================================================================
// Screen 3: Real ROM Intro Cinematic (Scrolling UP King Tower 0x02523CC + strings 15..21!)
// ============================================================================

void UrbzGame::render_intro_cinematic(uint32_t* fb) {
    // Scroll UP the real 240x512 King Tower sunset glass façade at crisp 2x (480px wide, zero divisions!)
    if (!ui_intro_tower_.pixels.empty()) {
        int max_y = std::max(1, ui_intro_tower_.height - SCREEN_H / 2);
        int scroll_y = std::clamp<int>(max_y - static_cast<int>(cine_timer_ * 26.0f), 0, max_y);
        for (int dy = 0; dy < SCREEN_H; ++dy) {
            int sy = std::min(ui_intro_tower_.height - 1, scroll_y + (dy >> 1));
            const uint32_t* srow = ui_intro_tower_.pixels.data() + sy * ui_intro_tower_.width;
            uint32_t* drow = fb + dy * SCREEN_W;
            for (int sx = 0; sx < GBA_W; ++sx) {
                uint32_t c = srow[sx];
                drow[sx * 2] = c;
                drow[sx * 2 + 1] = c;
            }
        }
    } else {
        std::fill(fb, fb + SCREEN_W * SCREEN_H, abgr(24, 12, 42));
    }

    // Cinematic letterbox bars
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, 0, 0, SCREEN_W, 30, abgr(12, 6, 22));
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, 0, SCREEN_H - 68, SCREEN_W, 68, abgr(12, 6, 22));
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, 0, 30, SCREEN_W, 2, abgr(148, 84, 204));
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, 0, SCREEN_H - 70, SCREEN_W, 2, abgr(148, 84, 204));

    // Exact Spanish ROM intro narration (strings 15..21)!
    std::string line1, line2;
    if (cine_slide_ == 0) {
        line1 = format_rom_str(15);
        line2 = format_rom_str(16);
    } else if (cine_slide_ == 1) {
        line1 = format_rom_str(17);
        line2 = format_rom_str(18);
    } else if (cine_slide_ == 2) {
        line1 = format_rom_str(19);
        line2 = format_rom_str(20);
    } else {
        line1 = format_rom_str(21);
        line2 = "Torre del Rey - Azotea";
    }

    draw_gba_text(fb, SCREEN_W, SCREEN_H, font_big_, (SCREEN_W - font_big_.measure(line1)) / 2,
                  SCREEN_H - 58, line1, abgr(255, 240, 108));
    draw_gba_text(fb, SCREEN_W, SCREEN_H, font_ui_, (SCREEN_W - font_ui_.measure(line2)) / 2,
                  SCREEN_H - 32, line2, abgr(255, 255, 255));

    std::string skip = "[START] Saltar";
    draw_gba_text(fb, SCREEN_W, SCREEN_H, font_hud_, SCREEN_W - font_hud_.measure(skip) - 10, 10, skip, abgr(200, 180, 232));
}

// ============================================================================
// Screen 3b: Playable GBA Window-Washing Minigame (Real Art 0x01DC610 + Tower 0x02523CC!)
// ============================================================================

void UrbzGame::render_window_minigame(uint32_t* fb) {
    if (mg_intro_card_) {
        blit_240x160_to_480x272(fb, ui_job_window_art_);
        draw_rect_alpha_buf(fb, SCREEN_W, SCREEN_H, 24, 184, SCREEN_W - 48, 76, abgr(38, 12, 64, 232));
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, 24, 184, SCREEN_W - 48, 2, abgr(178, 118, 228));
        draw_gba_text(fb, SCREEN_W, SCREEN_H, font_ui_, 38, 192, "LIMPIACRISTALES - TORRE DEL REY", abgr(255, 236, 104));
        draw_gba_text(fb, SCREEN_W, SCREEN_H, font_hud_, 38, 210,
                      "Mueve el andamio con [<-/->], limpia las 6 manchas con [X/Esp]", abgr(255, 255, 255));
        draw_gba_text(fb, SCREEN_W, SCREEN_H, font_hud_, 38, 224,
                      "y esquiva las palomas para ganar +$60 Simoleons.", abgr(220, 210, 245));
        draw_gba_text(fb, SCREEN_W, SCREEN_H, font_ui_, 38, 241, "[X / START] Empezar turno!", abgr(126, 255, 138));
        return;
    }

    // 1. Real King Tower 240x512 glass windows scrolling behind scaffold (2x crisp, zero divisions!)
    if (!ui_intro_tower_.pixels.empty()) {
        int sy0 = std::clamp<int>(static_cast<int>(mg_scroll_y_), 0, std::max(0, ui_intro_tower_.height - SCREEN_H / 2));
        for (int dy = 0; dy < SCREEN_H; ++dy) {
            int sy = std::min(ui_intro_tower_.height - 1, sy0 + (dy >> 1));
            const uint32_t* srow = ui_intro_tower_.pixels.data() + sy * ui_intro_tower_.width;
            uint32_t* drow = fb + dy * SCREEN_W;
            for (int sx = 0; sx < GBA_W; ++sx) {
                uint32_t c = srow[sx];
                drow[sx * 2] = c;
                drow[sx * 2 + 1] = c;
            }
        }
    }

    // 2. Dirty window smudges (brown/green grime until wiped!)
    for (const auto& sm : mg_smudges_) {
        if (sm.clean) continue;
        int sx = static_cast<int>(sm.x), sy = static_cast<int>(sm.y);
        draw_rect_alpha_buf(fb, SCREEN_W, SCREEN_H, sx - 16, sy - 12, 32, 24, abgr(118, 92, 54, 195));
        draw_rect_alpha_buf(fb, SCREEN_W, SCREEN_H, sx - 10, sy - 6, 20, 12, abgr(148, 122, 68, 210));
        draw_yellow_arrow_buf(fb, SCREEN_W, SCREEN_H, sx, sy - 26 + static_cast<int>(std::sin(ui_time_ * 7.0f) * 3.0f), 1);
    }

    // 3. Scaffold cables, steel deck & buckets at ends (faithful to ROM string 1776!)
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, 28, 0, 3, 224, abgr(72, 76, 88));
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, SCREEN_W - 31, 0, 3, 224, abgr(72, 76, 88));
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, 20, 216, SCREEN_W - 40, 12, abgr(132, 140, 156));
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, 20, 216, SCREEN_W - 40, 3, abgr(210, 216, 228));
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, 20, 196, SCREEN_W - 40, 3, abgr(176, 184, 198));
    // Buckets at each end
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, 26, 202, 16, 14, abgr(42, 132, 232));
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, SCREEN_W - 42, 202, 16, 14, abgr(42, 132, 232));

    // 4. Player Urb on scaffold (facing windows = dir 0, waving squeegee when wiping!)
    int px = static_cast<int>(mg_player_x_);
    int amode = (mg_wipe_timer_ > 0.0f) ? 2 : 0;
    draw_urb_buf(fb, SCREEN_W, SCREEN_H, player_app_, 0, false, amode, 0, px, 212, 2, true);
    if (mg_wipe_timer_ > 0.0f) {
        // Squeegee soap sparkle!
        draw_rect_alpha_buf(fb, SCREEN_W, SCREEN_H, px - 14, 132, 28, 10, abgr(192, 244, 255, 220));
    }

    // 5. Falling pigeon splats
    for (const auto& d : mg_drops_) {
        if (d.y < 0.0f) continue;
        int dx = static_cast<int>(d.x), dy = static_cast<int>(d.y);
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, dx - 4, dy - 4, 8, 8, abgr(235, 242, 225));
        draw_rect_buf(fb, SCREEN_W, SCREEN_H, dx - 2, dy - 2, 4, 4, abgr(168, 198, 128));
    }

    // 6. Top purple HUD bar
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, 0, 0, SCREEN_W, 26, abgr(58, 18, 92));
    draw_rect_buf(fb, SCREEN_W, SCREEN_H, 0, 26, SCREEN_W, 2, abgr(166, 108, 212));
    char hdr[96];
    std::snprintf(hdr, sizeof(hdr), "Ventanas limpias: %d/6    [X/Esp] Limpiar    [START] Terminar", mg_cleaned_);
    draw_gba_text(fb, SCREEN_W, SCREEN_H, font_hud_, 12, 8, hdr, abgr(255, 240, 112));
}

// ============================================================================
// Screen 4: Real GBA World + Branching 3D Portrait Dialogue + START Pause Menu
// ============================================================================

void UrbzGame::render_world(uint32_t* fb) {
    const int scale = zoom_2x_ ? 2 : 1;
    const int cx0 = static_cast<int>(cam_x_);
    const int cy0 = static_cast<int>(cam_y_);

    // 1. Real Room Background (Layer 0 + Layer 1) — ZERO runtime divisions + 32K LUT for locked 60 FPS on PSP!
    const int rw = cur_room_data_.width;
    const int rh = cur_room_data_.height;
    const uint16_t* bg_base = cur_room_data_.bg16.data();
    if (!zoom_2x_) {
        const int sx_lo = std::max(0, -cx0);
        const int sx_hi = std::min(SCREEN_W, rw - cx0);
        for (int sy = 0; sy < VIEW_H; ++sy) {
            int wy = cy0 + sy;
            uint32_t* drow = fb + sy * SCREEN_W;
            if (wy < 0 || wy >= rh) {
                std::fill(drow, drow + SCREEN_W, 0xFF000000u);
                continue;
            }
            if (sx_lo > 0) std::fill(drow, drow + sx_lo, 0xFF000000u);
            const uint16_t* srow = bg_base + size_t(wy) * size_t(rw) + cx0;
            for (int sx = sx_lo; sx < sx_hi; ++sx) {
                drow[sx] = g_lut5551[srow[sx] & 0x7FFFu];
            }
            if (sx_hi < SCREEN_W) std::fill(drow + sx_hi, drow + SCREEN_W, 0xFF000000u);
        }
    } else {
        for (int sy = 0; sy < VIEW_H; ++sy) {
            int wy = cy0 + (sy >> 1);
            uint32_t* drow = fb + sy * SCREEN_W;
            if (wy < 0 || wy >= rh) {
                std::fill(drow, drow + SCREEN_W, 0xFF000000u);
                continue;
            }
            const uint16_t* srow = bg_base + size_t(wy) * size_t(rw);
            for (int hx = 0; hx < SCREEN_W / 2; ++hx) {
                int wx = cx0 + hx;
                uint32_t c = (wx < 0 || wx >= rw) ? 0xFF000000u : g_lut5551[srow[wx] & 0x7FFFu];
                drow[hx * 2] = c;
                drow[hx * 2 + 1] = c;
            }
        }
    }

    // 1b. Draw authentic blue job sign on King Tower Rooftop (Room 2) so player clearly spots it!
    if (cur_room_ == 2) {
        int bx = (114 - cx0) * scale;
        int by = (290 - cy0) * scale;
        draw_shadow_buf(fb, SCREEN_W, VIEW_H, bx, by + 2 * scale, 9 * scale, 4 * scale);
        draw_rect_buf(fb, SCREEN_W, VIEW_H, bx - 2 * scale, by - 22 * scale, 4 * scale, 22 * scale, abgr(110, 122, 148));
        draw_rect_buf(fb, SCREEN_W, VIEW_H, bx - 12 * scale, by - 36 * scale, 24 * scale, 16 * scale, abgr(24, 52, 132));
        draw_rect_buf(fb, SCREEN_W, VIEW_H, bx - 10 * scale, by - 34 * scale, 20 * scale, 12 * scale, abgr(48, 144, 248));
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, bx - 4 * scale, by - 33 * scale, "$", abgr(255, 244, 112), scale);
    }

    // 2. Depth-sorted entities with real GBA ground shadows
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
            int stair_bob = (on_stairs_ && moving_) ? ((anim_frame_ % 3 == 0) ? -1 : 0) : 0;
            draw_urb_buf(fb, SCREEN_W, VIEW_H, player_app_, p_dir_, facing_left_,
                         amode, anim_frame_, (int(px_) - cx0) * scale, (int(py_) - cy0 + stair_bob) * scale, scale, true);
        } else {
            const auto& n = npcs_[it.idx];
            draw_urb_buf(fb, SCREEN_W, VIEW_H, n.app, n.dir, n.flip_x,
                         0, 0, (int(n.x) - cx0) * scale, (int(n.y) - cy0) * scale, scale, true);
        }
    }

    // 3. Real Room Foreground Overlay (Layer 2) — Per-row span culling + ZERO divisions!
    const uint16_t* fg_base = cur_room_data_.fg16.data();
    if (!zoom_2x_) {
        for (int sy = 0; sy < VIEW_H; ++sy) {
            int wy = cy0 + sy;
            if (wy < 0 || wy >= rh) continue;
            int r_lo = cur_room_data_.fg_min_x[wy];
            int r_hi = cur_room_data_.fg_max_x[wy];
            if (r_lo >= r_hi) continue;
            int sx0 = std::max(0, r_lo - cx0);
            int sx1 = std::min(SCREEN_W, r_hi - cx0);
            if (sx0 >= sx1) continue;
            const uint16_t* frow = fg_base + size_t(wy) * size_t(rw) + cx0;
            uint32_t* drow = fb + sy * SCREEN_W;
            for (int sx = sx0; sx < sx1; ++sx) {
                uint16_t c = frow[sx];
                if (c & 0x8000u) drow[sx] = g_lut5551[c & 0x7FFFu];
            }
        }
    } else {
        for (int sy = 0; sy < VIEW_H; ++sy) {
            int wy = cy0 + (sy >> 1);
            if (wy < 0 || wy >= rh) continue;
            int r_lo = cur_room_data_.fg_min_x[wy];
            int r_hi = cur_room_data_.fg_max_x[wy];
            if (r_lo >= r_hi) continue;
            int hx0 = std::max(0, r_lo - cx0);
            int hx1 = std::min(SCREEN_W / 2, r_hi - cx0);
            if (hx0 >= hx1) continue;
            const uint16_t* frow = fg_base + size_t(wy) * size_t(rw);
            uint32_t* drow = fb + sy * SCREEN_W;
            for (int hx = hx0; hx < hx1; ++hx) {
                uint16_t c = frow[cx0 + hx];
                if (c & 0x8000u) {
                    uint32_t px = g_lut5551[c & 0x7FFFu];
                    drow[hx * 2] = px;
                    drow[hx * 2 + 1] = px;
                }
            }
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

    // 5. Golden interaction arrow (or objective beacon on Window-Washing sign!)
    if (!menu_open_ && !dialog_open_ && !start_menu_open_ && !using_object_ && !buy_mode_) {
        if (nearest_kind_ != 0) {
            float tx = (nearest_kind_ == 1) ? objects_[nearest_idx_].x : npcs_[nearest_idx_].x;
            float ty = (nearest_kind_ == 1) ? objects_[nearest_idx_].y : npcs_[nearest_idx_].y;
            int bob = int(std::sin(ui_time_ * 7.5f) * 3.0f * scale);
            draw_yellow_arrow_buf(fb, SCREEN_W, VIEW_H, (int(tx) - cx0) * scale, (int(ty) - cy0 - 40) * scale + bob, scale);
        } else if (cur_room_ == 2 && story_stage_ == 0) {
            int bob = int(std::sin(ui_time_ * 7.5f) * 3.0f * scale);
            draw_yellow_arrow_buf(fb, SCREEN_W, VIEW_H, (114 - cx0) * scale, (290 - cy0 - 50) * scale + bob, scale);
        }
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

    // 7. Top room pill + authentic START menu hint
    if (!dialog_open_ && !start_menu_open_) {
        char rbuf[64];
        std::snprintf(rbuf, sizeof(rbuf), "%s", cur_room_data_.name.c_str());
        int rw = font_hud_.measure(rbuf, 1);
        draw_rect_alpha_buf(fb, SCREEN_W, VIEW_H, 6, 5, rw + 12, 16, abgr(32, 14, 52, 195));
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, 12, 8, rbuf, abgr(255, 255, 255), 1);

        std::string hint = "[START] Objetivos/Menú";
        int hw = font_hud_.measure(hint, 1);
        draw_rect_alpha_buf(fb, SCREEN_W, VIEW_H, SCREEN_W - hw - 14, 5, hw + 10, 16, abgr(32, 14, 52, 195));
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, SCREEN_W - hw - 9, 8, hint, abgr(224, 200, 255), 1);
    }

    // 8. Toast notification banner
    if (toast_timer_ > 0.0f && !start_menu_open_) {
        int tw = font_ui_.measure(toast_text_, 1);
        int tx = (SCREEN_W - tw) / 2;
        draw_rect_alpha_buf(fb, SCREEN_W, VIEW_H, tx - 10, 26, tw + 20, 18, abgr(52, 18, 86, 232));
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_ui_, tx, 30, toast_text_, abgr(255, 240, 104), 1);
    }

    // 9. Contextual Action Menu
    if (menu_open_) {
        int mw = 196;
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

    // 10. REAL GBA DIALOGUE BOX WITH FLOATING 3D PORTRAIT & BRANCHING PLAYER CHOICES!
    if (dialog_open_) {
        bool has_choices = (dialog_seq_idx_ >= 0 && dialog_seq_idx_ < static_cast<int>(dialog_seq_.size()) &&
                            !dialog_seq_[dialog_seq_idx_].opt_a.empty());

        if (dialog_portrait_ >= 0 && dialog_portrait_ < 20 && !portraits_[dialog_portrait_].pixels.empty()) {
            const Sprite& pr = portraits_[dialog_portrait_];
            int px_p = SCREEN_W - pr.width - 14;
            int py_p = VIEW_H - 76 - pr.height + 8;
            draw_sprite_buf(fb, SCREEN_W, VIEW_H, pr, px_p, py_p, false, 1);
        }

        // Branching choice box floating on the left above the dialogue box (just like GBA!)
        if (has_choices) {
            const auto& st = dialog_seq_[dialog_seq_idx_];
            int cw = 280, ch = 50;
            int cx = 14, cy = VIEW_H - 152;
            draw_rect_buf(fb, SCREEN_W, VIEW_H, cx - 2, cy - 2, cw + 4, ch + 4, abgr(34, 12, 54));
            draw_rect_buf(fb, SCREEN_W, VIEW_H, cx, cy, cw, ch, abgr(166, 108, 212));
            draw_rect_buf(fb, SCREEN_W, VIEW_H, cx + 3, cy + 3, cw - 6, ch - 6, abgr(58, 18, 92));
            const std::string* opts[2] = { &st.opt_a, &st.opt_b };
            for (int i = 0; i < 2; ++i) {
                int oy = cy + 6 + i * 20;
                bool sel = (dialog_choice_cursor_ == i);
                draw_rect_buf(fb, SCREEN_W, VIEW_H, cx + 6, oy, cw - 12, 18, sel ? abgr(168, 44, 255) : abgr(44, 14, 72));
                draw_gba_text(fb, SCREEN_W, VIEW_H, font_ui_, cx + 12, oy + 4, *opts[i],
                              sel ? abgr(255, 248, 128) : abgr(255, 255, 255), 1);
            }
        }

        int bx = 12, by = VIEW_H - 78, bw = SCREEN_W - 24, bh = 72;
        int nw = std::max(112, font_ui_.measure(dialog_title_, 1) + 20);
        draw_rect_buf(fb, SCREEN_W, VIEW_H, bx - 2, by - 20, nw + 4, 22, abgr(34, 12, 54));
        draw_rect_buf(fb, SCREEN_W, VIEW_H, bx, by - 18, nw, 20, abgr(166, 108, 212));
        draw_rect_buf(fb, SCREEN_W, VIEW_H, bx + 3, by - 15, nw - 6, 15, abgr(74, 26, 112));
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_ui_, bx + 10, by - 12, dialog_title_, abgr(255, 236, 108), 1);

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

    // 12. Authentic START Pause Menu (Objetivos / Rep / Bolsillos / Ciudad)
    if (start_menu_open_) {
        render_start_menu(fb);
    }

    if (fade_timer_ > 0.0f) {
        uint8_t a = static_cast<uint8_t>(std::min(255.0f, (fade_timer_ / 0.24f) * 255.0f));
        draw_rect_alpha_buf(fb, SCREEN_W, VIEW_H, 0, 0, SCREEN_W, VIEW_H, abgr(12, 6, 20, a));
    }

    render_purple_hud(fb);
}

void UrbzGame::render_start_menu(uint32_t* fb) {
    int bx = 26, by = 10, bw = SCREEN_W - 52, bh = VIEW_H - 20;
    draw_rect_buf(fb, SCREEN_W, VIEW_H, bx - 2, by - 2, bw + 4, bh + 4, abgr(28, 10, 48));
    draw_rect_buf(fb, SCREEN_W, VIEW_H, bx, by, bw, bh, abgr(166, 108, 212));
    draw_rect_buf(fb, SCREEN_W, VIEW_H, bx + 4, by + 4, bw - 8, bh - 8, abgr(58, 18, 92));

    // 4 GBA tabs across top
    const char* TABS[4] = { "Objetivos", "Rep", "Bolsillos", "Ciudad" };
    int tw = (bw - 16) / 4;
    for (int t = 0; t < 4; ++t) {
        int tx = bx + 8 + t * tw;
        bool active = (t == start_menu_tab_);
        draw_rect_buf(fb, SCREEN_W, VIEW_H, tx, by + 8, tw - 4, 20, active ? abgr(168, 44, 255) : abgr(42, 14, 68));
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_ui_, tx + (tw - 4 - font_ui_.measure(TABS[t])) / 2, by + 12, TABS[t],
                      active ? abgr(255, 248, 128) : abgr(215, 200, 235));
    }

    int cy = by + 36;
    if (start_menu_tab_ == 0) {
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_ui_, bx + 16, cy, "Capítulo 1: Torre del Rey", abgr(255, 232, 104));
        struct GoalRow { bool done; const char* text; };
        GoalRow goals[4] = {
            { goal_washed_,     "Limpiar las ventanas en la Azotea" },
            { goal_ate_,        "Comer en la expendedora gratis (Vestíbulo)" },
            { goal_showered_,   "Ducharte en el Ático incompleto" },
            { goal_met_darius_, "Hablar con Darius en la Plaza de Miniópolis" },
        };
        for (int i = 0; i < 4; ++i) {
            int gy = cy + 22 + i * 24;
            draw_rect_buf(fb, SCREEN_W, VIEW_H, bx + 16, gy, bw - 32, 19, abgr(44, 14, 72));
            std::string line = std::string(goals[i].done ? "[OK] " : "[  ] ") + goals[i].text;
            draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, bx + 22, gy + 5, line,
                          goals[i].done ? abgr(118, 255, 132) : abgr(255, 255, 255));
        }
    } else if (start_menu_tab_ == 1) {
        std::string gline = "Grupo Rep: " + std::string(rep_group_name(player_app_.rep_group));
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_ui_, bx + 16, cy, gline, abgr(255, 232, 104));
        int shown = 0;
        for (const auto& n : npcs_) {
            if (shown >= 5) break;
            int ry = cy + 22 + shown * 22;
            draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, bx + 18, ry + 3, n.name, abgr(255, 255, 255));
            draw_rect_buf(fb, SCREEN_W, VIEW_H, bx + 190, ry + 4, 150, 10, abgr(34, 12, 54));
            draw_rect_buf(fb, SCREEN_W, VIEW_H, bx + 192, ry + 6, (146 * n.relation) / 100, 6, abgr(48, 218, 72));
            draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, bx + 350, ry + 3, std::to_string(n.relation) + "%", abgr(220, 210, 245));
            ++shown;
        }
    } else if (start_menu_tab_ == 2) {
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_ui_, bx + 16, cy, "Bolsillos de " + player_app_.name, abgr(255, 232, 104));
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, bx + 20, cy + 24, "* Cubo y limpiacristales de Torre del Rey", abgr(255, 255, 255));
        if (story_stage_ >= 2) {
            draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, bx + 20, cy + 44, "* Llave provisional del Ático incompleto", abgr(148, 255, 160));
        }
        int bought = 0;
        for (const auto& o : objects_) if (o.user_bought) ++bought;
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, bx + 20, cy + 68,
                      "Muebles comprados: " + std::to_string(bought) + "  |  Simoleons: $" + std::to_string(simoleons_),
                      abgr(220, 200, 255));
        draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, bx + 20, cy + 92,
                      "Consejo: Mantén [Shift / Cuadrado] para correr.", abgr(255, 236, 130));
    } else {
        // Tab 3: Guardar + Viaje Rápido (10 zonas) + Volver al Título
        int total_items = NUM_ROOMS + 2;
        int start_i = std::max(0, start_menu_cursor_ - 5);
        for (int row = 0; row < 6 && (start_i + row) < total_items; ++row) {
            int idx = start_i + row;
            int iy = cy + row * 21;
            bool sel = (idx == start_menu_cursor_);
            draw_rect_buf(fb, SCREEN_W, VIEW_H, bx + 14, iy, bw - 28, 18, sel ? abgr(168, 44, 255) : abgr(42, 14, 68));
            std::string lbl;
            if (idx == 0) lbl = "Guardar partida (urbz_save.dat)";
            else if (idx <= NUM_ROOMS) lbl = "Viajar: " + std::string(ROOMS_META[idx - 1].name);
            else lbl = "Volver a la Pantalla de Título";
            draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, bx + 22, iy + 4, lbl,
                          sel ? abgr(255, 248, 128) : abgr(255, 255, 255));
        }
    }

    draw_gba_text(fb, SCREEN_W, VIEW_H, font_hud_, bx + 14, by + bh - 18,
                  "[L/R] Pestañas   [X/Esp] Elegir   [START/Esc] Volver", abgr(216, 198, 244));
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
        case GameScreen::INTRO_SPLASH:     render_intro_splash(framebuffer); break;
        case GameScreen::TITLE:            render_title(framebuffer); break;
        case GameScreen::CREATE_A_BOD:     render_create_a_bod(framebuffer); break;
        case GameScreen::INTRO_CINEMATIC:  render_intro_cinematic(framebuffer); break;
        case GameScreen::MINIGAME_WINDOWS: render_window_minigame(framebuffer); break;
        case GameScreen::PLAYING:          render_world(framebuffer); break;
    }
}
