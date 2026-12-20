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
    bool load_mem(const uint8_t* ptr, size_t len);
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
    std::vector<uint16_t> fg_min_x; // Per-row leftmost opaque Layer-2 pixel (for fast 60 FPS culling!)
    std::vector<uint16_t> fg_max_x; // Per-row rightmost opaque Layer-2 pixel (0 = empty row)
    std::vector<uint8_t> col_grid; // 8x8px real GBA collision grid (bits 0..5=type, bit6=L2 flag)

    bool load(const std::string& path);
    uint8_t collision_at(int px, int py) const;
    bool is_walkable_point(float fx, float fy) const;
    bool is_walkable(int px, int py) const;
    bool is_stairs_at(float fx, float fy) const;
};

struct StringBank {
    std::vector<std::string> strings;
    bool load(const std::string& path);
    bool load_mem(const uint8_t* ptr, size_t len);
    const std::string& get(size_t idx) const;
};

struct InputState {
    float move_x = 0.0f;
    float move_y = 0.0f;
    bool run_held = false;         // PSP Square/Circle held / PC Shift held (GBA B-button sprint)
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
    INTRO_SPLASH,
    TITLE,
    CREATE_A_BOD,
    INTRO_CINEMATIC,
    MINIGAME_WINDOWS,
    PLAYING
};

struct UrbAppearance {
    int gender = 0;       // 0 = Chico, 1 = Chica
    int skin_tone = 0;    // 0..3
    int hair_style = 2;   // 0..3
    int hair_color = 0;   // 0..5
    int shirt_color = 0;  // 0..5
    int pants_color = 0;  // 0..4
    int rep_group = 0;    // 0=Macarras, 1=Empollones, 2=Bohemios, 3=Ricachones
    std::string name = "Urb";
};

bool load_utex(const std::string& path, Sprite& out);
bool load_utex_mem(const uint8_t* ptr, size_t len, Sprite& out);
bool load_u8tx(const std::string& path, IndexedSprite& out);
bool load_u8tx_mem(const uint8_t* ptr, size_t len, IndexedSprite& out);

class UrbzGame {
public:
    using ProgressCb = void(*)(const char* msg, int pct);
    bool init(const std::string& asset_dir, const std::string& save_path = "urbz_save.dat",
              ProgressCb on_progress = nullptr);
    void set_screen(GameScreen s);
    void set_cab_phase(int phase);
    void set_room(int room_idx, bool do_fade = false, float custom_x = -1.0f, float custom_y = -1.0f);
    void force_dialog_preview();
    void force_start_menu_preview();
    void force_opening_scene_preview();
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
        int motive_idx = 0; // 0..7, -2 = travel to target_room, -3 = window washing job!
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

    struct DialogStep {
        std::string speaker;
        int portrait = -1;
        std::string text;
        std::string opt_a;
        std::string opt_b;
        int next_a = -1; // -1 = next index, -2 = end sequence
        int next_b = -1;
    };

    struct SfxVoice {
        std::atomic<int> clip_idx{ -1 };
        std::atomic<int> pos{ 0 };
    };

    std::string asset_dir_;
    std::string save_path_;
    bool has_save_ = false;
    bool title_menu_open_ = false;
    int title_cursor_ = 0;

    GameScreen screen_ = GameScreen::INTRO_SPLASH;
    float ui_time_ = 0.0f;
    float splash_timer_ = 0.0f;
    float cine_timer_ = 0.0f;
    int cine_slide_ = 0;
    bool zoom_2x_ = false;

    // Toast notification
    std::string toast_text_;
    float toast_timer_ = 0.0f;

    // Real ROM Fonts
    GbaFont font_hud_;
    GbaFont font_ui_;
    GbaFont font_big_;

    // Real ROM UI Sprites, Intro Splashes & Portraits
    Sprite ui_splash_ea_;
    Sprite ui_splash_maxis_;
    Sprite ui_intro_tower_;
    Sprite ui_job_window_art_;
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

    // Interactive Window-Washing Minigame state (real King Tower 0x02523CC!)
    struct Smudge { float x, y; bool clean; };
    struct BirdDrop { float x, y, vy; bool active; };
    bool mg_intro_card_ = true;
    float mg_player_x_ = 240.0f;
    float mg_scroll_y_ = 0.0f;
    float mg_timer_ = 0.0f;
    float mg_wipe_timer_ = 0.0f;
    int mg_cleaned_ = 0;
    int mg_hits_ = 0;
    std::vector<Smudge> mg_smudges_;
    std::vector<BirdDrop> mg_drops_;
    void start_window_minigame();
    void render_window_minigame(uint32_t* fb);

    // Real Krawall GBA Soundtrack & SFX
    PcmClip bgm_clips_[3]; // 0=title, 1=urbania, 2=chill
    PcmClip sfx_clips_[4]; // 0=click, 1=confirm, 2=cash, 3=talk
    std::atomic<int> cur_bgm_{ 0 };
    std::atomic<int> bgm_pos_{ 0 };
    SfxVoice sfx_voices_[4];
    int sfx_rr_ = 0;
    bool audio_ready_ = false;

    // Dynamic single-room buffer (PSP-1000 RAM safe)
    static const RoomMeta ROOMS_META[NUM_ROOMS];
    RealRoom cur_room_data_;
    int cur_room_ = 2; // Opens on King Tower Rooftop!
    float fade_timer_ = 0.0f;

    // Text, Characters, Furniture
    StringBank texts_;
    GenderSprites genders_[2];
    std::vector<Sprite> furn_sprites_;
    std::vector<WorldObject> objects_;
    std::vector<RoomNpc> npcs_;

    // Create-a-Bod 4-Phase State (0=Cuerpo, 1=Ropa, 2=Preguntas Rep, 3=Nombre+Confirmar)
    UrbAppearance player_app_;
    int cab_phase_ = 0;
    int cab_cursor_ = 0;
    int cab_scroll_ = 0;
    int cab_style_ = 0;
    int cab_preview_dir_ = 4;
    bool cab_preview_flip_ = false;
    float cab_rot_timer_ = 0.0f;
    // Quiz state
    int quiz_q_ = 0;
    int quiz_cursor_ = 0;
    int quiz_scores_[4] = { 0, 0, 0, 0 };
    bool quiz_done_ = false;
    // Name keyboard & confirmation
    int kbd_row_ = 0;
    int kbd_col_ = 0;
    bool kbd_lower_ = false;
    bool cab_confirm_open_ = false;
    int cab_confirm_cursor_ = 0;

    // Story / Chapter 1 State (faithful to GBA opening!)
    // 0 = Just arrived on Rooftop (Cris intro -> must wash windows)
    // 1 = Windows washed (Cris fires you -> opens Attic & Lobby)
    // 2 = Free exploration + Chapter 1 goals active!
    int story_stage_ = 0;
    bool goal_washed_ = false;
    bool goal_ate_ = false;
    bool goal_showered_ = false;
    bool goal_met_darius_ = false;
    bool opening_cutscene_pending_ = false;
    float opening_delay_ = 0.0f;

    // Player physics & animation state
    float px_ = 240.0f, py_ = 320.0f;
    float p_vx_ = 0.0f, p_vy_ = 0.0f;
    int p_dir_ = 4;
    bool facing_left_ = false;
    bool moving_ = false;
    bool running_ = false;
    bool on_stairs_ = false;
    float walk_dist_ = 0.0f;
    int anim_frame_ = 0;
    float door_cooldown_ = 0.0f;

    // Timed object interaction
    bool using_object_ = false;
    int active_obj_idx_ = -1;
    float use_progress_ = 0.0f;
    float use_duration_ = 1.6f;

    // Camera
    float cam_x_ = 0.0f, cam_y_ = 0.0f;

    // 8 authentic GBA Urbz motives
    float motives_[8] = { 0.68f, 0.72f, 0.76f, 0.60f, 0.74f, 0.88f, 0.62f, 0.78f };
    int simoleons_ = 150;
    float game_minutes_ = 9.0f * 60.0f + 0.0f; // 9:00 am shift start!

    // Nearest interactable
    int nearest_kind_ = 0; // 0=none, 1=object, 2=npc
    int nearest_idx_ = -1;

    // Contextual action menu
    bool menu_open_ = false;
    std::string menu_title_;
    std::vector<ContextOption> menu_opts_;
    int menu_cursor_ = 0;

    // Authentic START Pause Menu (Objetivos / Rep / Bolsillos / Ciudad)
    bool start_menu_open_ = false;
    int start_menu_tab_ = 0; // 0=Objetivos, 1=Rep, 2=Bolsillos, 3=Ciudad/Guardar
    int start_menu_cursor_ = 0;

    // Real GBA dialogue & interactive branching sequence
    bool dialog_open_ = false;
    std::string dialog_title_;
    std::string dialog_text_;
    int dialog_portrait_ = -1;
    std::vector<DialogStep> dialog_seq_;
    int dialog_seq_idx_ = -1;
    int dialog_choice_cursor_ = 0;
    int dialog_on_finish_event_ = 0; // 0=none, 1=start_window_goal, 2=finish_firing_unlock

    // Buy mode
    bool buy_mode_ = false;
    int selected_furn_ = 0;

    // Virtual 240x160 GBA scratch canvas
    std::vector<uint32_t> gba_fb_;

    // Helpers
    static const char* rep_group_name(int g);
    std::string format_rom_str(size_t idx) const;
    void play_bgm(int bgm_idx);
    void play_sfx(int sfx_idx);
    void show_toast(const std::string& msg, float dur = 2.0f);
    void build_character_palettes(const UrbAppearance& app,
                                  std::array<uint32_t, 16>& out_body,
                                  std::array<uint32_t, 16>& out_head) const;
    void populate_rooms();
    void start_new_story_game();
    void start_cris_intro_dialog();
    void start_cris_fired_dialog();
    void start_dialog_sequence(std::vector<DialogStep> seq, int on_finish_event = 0);
    bool collides_at(float wx, float wy) const;
    void move_player_with_sliding(float dx, float dy);
    void check_auto_doors();
    void update_nearest_target();
    void open_interaction_menu();
    void execute_menu_option(int action_id);

    // Drawing primitives
    static void draw_rect_buf(uint32_t* fb, int fbw, int fbh, int x, int y, int w, int h, uint32_t abgr);
    static void draw_rect_alpha_buf(uint32_t* fb, int fbw, int fbh, int x, int y, int w, int h, uint32_t abgr);
    static void draw_shadow_buf(uint32_t* fb, int fbw, int fbh, int cx, int cy, int rx, int ry);
    static void draw_sprite_buf(uint32_t* fb, int fbw, int fbh, const Sprite& spr, int x, int y,
                                bool flip_x = false, int scale = 1);
    static void draw_indexed_buf(uint32_t* fb, int fbw, int fbh, const IndexedSprite& spr,
                                 const std::array<uint32_t, 16>& pal,
                                 int x, int y, bool flip_x = false, int scale = 1);
    void draw_urb_buf(uint32_t* fb, int fbw, int fbh, const UrbAppearance& app, int dir, bool flip_x,
                      int anim_mode, int frame, int sx, int sy, int scale = 1, bool with_shadow = true);
    static void draw_gba_text(uint32_t* fb, int fbw, int fbh, const GbaFont& font,
                              int x, int y, const std::string& utf8, uint32_t fg_abgr,
                              int scale = 1, int max_w = 0);
    static void draw_yellow_arrow_buf(uint32_t* fb, int fbw, int fbh, int cx, int cy, int scale = 1);

    // Screen renderers
    void render_intro_splash(uint32_t* fb);
    void render_title(uint32_t* fb);
    void render_create_a_bod(uint32_t* fb);
    void render_intro_cinematic(uint32_t* fb);
    void render_world(uint32_t* fb);
    void render_start_menu(uint32_t* fb);
    void render_purple_hud(uint32_t* fb);
};
