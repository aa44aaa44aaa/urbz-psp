#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

constexpr int SCREEN_W = 480;
constexpr int SCREEN_H = 272;
constexpr int AUDIO_RATE = 22050;
constexpr int NUM_ROOMS = 10;

struct Sprite {
    int width = 0;
    int height = 0;
    int pivot_x = 0;
    int pivot_y = 0;
    std::vector<uint32_t> pixels; // 0xAABBGGRR
};

struct IndexedSprite {
    int width = 0;
    int height = 0;
    int pivot_x = 0;
    int pivot_y = 0;
    std::vector<uint8_t> indices; // 0..15 palette indices
};

struct PcmClip {
    uint32_t rate = AUDIO_RATE;
    std::vector<int16_t> samples;
    bool load(const std::string& path);
};

struct GbaFont {
    uint16_t first = 0x20;
    uint16_t last = 0xB9;
    uint16_t height = 9;
    std::vector<uint8_t> widths;
    std::vector<uint16_t> offsets;
    std::vector<uint8_t> data;

    bool load(const std::string& path);
    int measure(const std::string& utf8, int scale = 1) const;
};

struct RealRoom {
    std::string id;
    std::string name;
    int width = 0;
    int height = 0;
    int col_w = 0;
    int col_h = 0;
    std::vector<uint16_t> bg16;    // ABGR1555: Layer 0 + Layer 1
    std::vector<uint16_t> fg16;    // ABGR1555 (bit15=alpha): Layer 2 foreground overlay
    std::vector<uint8_t> col_grid; // 8x8px real GBA collision grid

    bool load(const std::string& path);
    uint8_t collision_at(int px, int py) const;
    bool is_walkable(int px, int py) const;
};

struct StringBank {
    std::vector<std::string> strings;
    bool load(const std::string& path);
    const std::string& get(size_t idx) const;
};

struct InputState {
    float move_x = 0.0f;
    float move_y = 0.0f;
    bool up_pressed = false;
    bool down_pressed = false;
    bool left_pressed = false;
    bool right_pressed = false;
    bool action_pressed = false;   // PSP Cross / PC Space or Z
    bool cancel_pressed = false;   // PSP Circle / PC Escape or X
    bool buy_toggle = false;       // PSP Triangle / PC B
    bool start_pressed = false;    // PSP Start / PC Enter
    bool prev_item = false;        // PSP L / PC Q
    bool next_item = false;        // PSP R / PC E
    bool select_pressed = false;   // PSP Select / PC TAB (toggle 1x/2x zoom)
};

enum class GameScreen {
    TITLE,
    CREATE_A_BOD,
    PLAYING
};

struct UrbAppearance {
    int gender = 0;       // 0 = Chico, 1 = Chica
    int skin_tone = 0;    // 0..3
    int hair_style = 2;   // 0..3
    int hair_color = 0;   // 0..5
    int shirt_color = 0;  // 0..5
    int pants_color = 0;  // 0..4
    std::string name = "Urb";
};

bool load_utex(const std::string& path, Sprite& out);
bool load_u8tx(const std::string& path, IndexedSprite& out);

class UrbzGame {
public:
    bool init(const std::string& asset_dir, const std::string& save_path = "urbz_save.dat");
    void set_screen(GameScreen s);
    void set_room(int room_idx, bool do_fade = false);
    void force_dialog_preview(); // For automated screenshot verification
    void update(float dt, const InputState& in);
    void render(uint32_t* framebuffer); // 480x272 ABGR8888

    // Thread-safe real-time Krawall BGM + SFX audio mixer (output_rate = 22050 on PC, 44100 on PSP)
    void mix_audio(int16_t* stereo_out, int frames, int output_rate = AUDIO_RATE);

    bool save_game() const;
    bool load_game();

private:
    struct RoomMeta {
        const char* id;
        const char* name;
        int bgm_idx;      // 0=title/kingtower, 1=urbania/upbeat, 2=chill/apt
        float spawn_x;
        float spawn_y;
        float min_cam_x;
        float min_cam_y;
    };

    struct GenderSprites {
        IndexedSprite body_idle[5];
        std::vector<IndexedSprite> body_walk[5];
        std::vector<IndexedSprite> body_act;
        IndexedSprite head_idle[4][5];
        std::vector<IndexedSprite> head_walk[4][5];
        std::vector<IndexedSprite> head_act[4];
    };

    struct WorldObject {
        int room_idx = 0;
        float x = 0.0f, y = 0.0f;
        float radius = 14.0f;
        int furn_id = -1;
        std::string label;
        std::string action_verb;
        int desc_str_id = -1;
        int motive_idx = 0; // 0..7, or -2 = travel to target_room
        float motive_gain = 0.35f;
        float use_duration = 1.6f;
        int target_room = -1;
        bool user_bought = false;
    };

    struct RoomNpc {
        int room_idx = 0;
        float x = 0.0f, y = 0.0f;
        int dir = 3;
        bool flip_x = false;
        std::string name;
        int portrait_idx = 0; // Index into real ROM portraits (0..19)
        UrbAppearance app;
        int relation = 25;
        float timer = 0.0f;
        std::string line_chat;
        std::string line_joke;
        std::string line_compliment;
    };

    struct ContextOption {
        std::string label;
        int action_id;
    };

    struct SfxVoice {
        std::atomic<int> clip_idx{ -1 };
        std::atomic<int> pos{ 0 };
    };

    std::string asset_dir_;
    std::string save_path_;
    bool has_save_ = false;
    int title_cursor_ = 0; // 0=Continuar (if has_save_), 1=Nueva Partida

    GameScreen screen_ = GameScreen::TITLE;
    float ui_time_ = 0.0f;
    bool zoom_2x_ = false;

    // Toast notification (e.g. "¡Partida guardada!")
    std::string toast_text_;
    float toast_timer_ = 0.0f;

    // Real ROM Fonts
    GbaFont font_hud_;
    GbaFont font_ui_;
    GbaFont font_big_;

    // Real ROM UI Sprites & Portraits
    Sprite ui_title_bg_;
    Sprite ui_title_static_[5];
    Sprite ui_title_logo_es_;
    Sprite ui_create_bg_tile_;
    Sprite ui_create_frame_;
    Sprite ui_create_sel_bar_;
    Sprite ui_btn_a_;
    Sprite ui_hud_bottom_;
    Sprite ui_menu_actions_;
    Sprite ui_menu_buy_;
    Sprite ui_dialog_box_;
    Sprite ui_bubble_excl_;
    Sprite ui_plumbob_[8];
    Sprite portraits_[20];

    // Real Krawall GBA Soundtrack & SFX
    PcmClip bgm_clips_[3]; // 0=title, 1=urbania, 2=chill
    PcmClip sfx_clips_[4]; // 0=click, 1=confirm, 2=cash, 3=talk
    std::atomic<int> cur_bgm_{ 0 };
    std::atomic<int> bgm_pos_{ 0 };
    SfxVoice sfx_voices_[4];
    int sfx_rr_ = 0;
    bool audio_ready_ = false;

    // Dynamic single-room buffer (keeps PSP-1000 RAM super low across all 10 real rooms!)
    static const RoomMeta ROOMS_META[NUM_ROOMS];
    RealRoom cur_room_data_;
    int cur_room_ = 0;
    float fade_timer_ = 0.0f;

    // Text, Characters, Furniture
    StringBank texts_;
    GenderSprites genders_[2];
    std::vector<Sprite> furn_sprites_;
    std::vector<WorldObject> objects_;
    std::vector<RoomNpc> npcs_;

    // Create-a-Bod state
    UrbAppearance player_app_;
    int cab_cursor_ = 0;
    int cab_scroll_ = 0;
    int cab_preview_dir_ = 4;
    bool cab_preview_flip_ = false;
    float cab_rot_timer_ = 0.0f;

    // Player state
    float px_ = 285.0f, py_ = 270.0f;
    float p_vx_ = 0.0f, p_vy_ = 0.0f;
    int p_dir_ = 4;
    bool facing_left_ = false;
    bool moving_ = false;
    float anim_timer_ = 0.0f;
    int anim_frame_ = 0;

    // Timed object interaction
    bool using_object_ = false;
    int active_obj_idx_ = -1;
    float use_progress_ = 0.0f;
    float use_duration_ = 1.6f;

    // Camera
    float cam_x_ = 0.0f, cam_y_ = 0.0f;

    // 8 authentic GBA Urbz motives
    float motives_[8] = { 0.72f, 0.80f, 0.65f, 0.58f, 0.75f, 0.88f, 0.60f, 0.78f };
    int simoleons_ = 1156;
    float game_minutes_ = 10.0f * 60.0f + 34.0f;

    // Nearest interactable
    int nearest_kind_ = 0; // 0=none, 1=object, 2=npc
    int nearest_idx_ = -1;

    // Contextual action menu
    bool menu_open_ = false;
    std::string menu_title_;
    std::vector<ContextOption> menu_opts_;
    int menu_cursor_ = 0;

    // Real GBA dialogue overlay (with real 3D NPC portrait!)
    bool dialog_open_ = false;
    std::string dialog_title_;
    std::string dialog_text_;
    int dialog_portrait_ = -1;

    // Buy mode
    bool buy_mode_ = false;
    int selected_furn_ = 0;

    // Virtual 240x160 GBA scratch canvas
    std::vector<uint32_t> gba_fb_;

    // Helpers
    void play_bgm(int bgm_idx);
    void play_sfx(int sfx_idx);
    void show_toast(const std::string& msg, float dur = 2.0f);
    void build_character_palettes(const UrbAppearance& app,
                                  std::array<uint32_t, 16>& out_body,
                                  std::array<uint32_t, 16>& out_head) const;
    void populate_rooms();
    bool collides_at(float wx, float wy) const;
    void update_nearest_target();
    void open_interaction_menu();
    void execute_menu_option(int action_id);

    // Drawing primitives
    static void draw_rect_buf(uint32_t* fb, int fbw, int fbh, int x, int y, int w, int h, uint32_t abgr);
    static void draw_rect_alpha_buf(uint32_t* fb, int fbw, int fbh, int x, int y, int w, int h, uint32_t abgr);
    static void draw_sprite_buf(uint32_t* fb, int fbw, int fbh, const Sprite& spr, int x, int y,
                                bool flip_x = false, int scale = 1);
    static void draw_indexed_buf(uint32_t* fb, int fbw, int fbh, const IndexedSprite& spr,
                                 const std::array<uint32_t, 16>& pal,
                                 int x, int y, bool flip_x = false, int scale = 1);
    void draw_urb_buf(uint32_t* fb, int fbw, int fbh, const UrbAppearance& app, int dir, bool flip_x,
                      int anim_mode, int frame, int sx, int sy, int scale = 1);
    static void draw_gba_text(uint32_t* fb, int fbw, int fbh, const GbaFont& font,
                              int x, int y, const std::string& utf8, uint32_t fg_abgr,
                              int scale = 1, int max_w = 0);
    static void draw_yellow_arrow_buf(uint32_t* fb, int fbw, int fbh, int cx, int cy, int scale = 1);

    // Screen renderers
    void render_title(uint32_t* fb);
    void render_create_a_bod(uint32_t* fb);
    void render_world(uint32_t* fb);
    void render_purple_hud(uint32_t* fb);
};
