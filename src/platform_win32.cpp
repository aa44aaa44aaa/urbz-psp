#include "urbz_game.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static std::atomic<bool> g_running{ true };

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE || msg == WM_DESTROY) {
        g_running.store(false);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static bool key_down(int vk) {
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

static void save_ppm(const std::string& path, const uint32_t* fb) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::fprintf(f, "P6\n%d %d\n255\n", SCREEN_W, SCREEN_H);
    for (int i = 0; i < SCREEN_W * SCREEN_H; ++i) {
        uint32_t c = fb[i];
        uint8_t rgb[3] = { uint8_t(c & 0xFF), uint8_t((c >> 8) & 0xFF), uint8_t((c >> 16) & 0xFF) };
        std::fwrite(rgb, 1, 3, f);
    }
    std::fclose(f);
}

// Lightweight zero-DLL Windows audio streaming thread (waveOut, 22050Hz stereo 16-bit)
static void win_audio_thread(UrbzGame* game) {
    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = 2;
    wfx.nSamplesPerSec = AUDIO_RATE;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = 4;
    wfx.nAvgBytesPerSec = AUDIO_RATE * 4;

    HWAVEOUT hwo = nullptr;
    if (waveOutOpen(&hwo, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        return;
    }

    constexpr int NUM_BUFS = 4;
    constexpr int FRAMES = 1024;
    std::vector<int16_t> bufs[NUM_BUFS];
    WAVEHDR hdrs[NUM_BUFS]{};

    for (int i = 0; i < NUM_BUFS; ++i) {
        bufs[i].assign(FRAMES * 2, 0);
        hdrs[i].lpData = reinterpret_cast<LPSTR>(bufs[i].data());
        hdrs[i].dwBufferLength = FRAMES * 4;
        waveOutPrepareHeader(hwo, &hdrs[i], sizeof(WAVEHDR));
        game->mix_audio(bufs[i].data(), FRAMES, AUDIO_RATE);
        waveOutWrite(hwo, &hdrs[i], sizeof(WAVEHDR));
    }

    while (g_running.load()) {
        bool queued = false;
        for (int i = 0; i < NUM_BUFS; ++i) {
            if (hdrs[i].dwFlags & WHDR_DONE) {
                game->mix_audio(bufs[i].data(), FRAMES, AUDIO_RATE);
                waveOutWrite(hwo, &hdrs[i], sizeof(WAVEHDR));
                queued = true;
            }
        }
        if (!queued) Sleep(8);
    }

    waveOutReset(hwo);
    for (int i = 0; i < NUM_BUFS; ++i) {
        waveOutUnprepareHeader(hwo, &hdrs[i], sizeof(WAVEHDR));
    }
    waveOutClose(hwo);
}

int main(int argc, char** argv) {
    std::string asset_dir = "assets/psp_pack";
    std::string screenshot_path;
    std::string start_screen = "intro";
    int start_room = -1;
    bool preview_dialog = false;
    bool preview_start_menu = false;
    bool preview_opening = false;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
            screenshot_path = argv[++i];
        } else if (std::strcmp(argv[i], "--assets") == 0 && i + 1 < argc) {
            asset_dir = argv[++i];
        } else if (std::strcmp(argv[i], "--screen") == 0 && i + 1 < argc) {
            start_screen = argv[++i];
        } else if (std::strcmp(argv[i], "--room") == 0 && i + 1 < argc) {
            start_room = std::atoi(argv[++i]);
        } else if (std::strcmp(argv[i], "--dialog") == 0) {
            preview_dialog = true;
        } else if (std::strcmp(argv[i], "--start-menu") == 0) {
            preview_start_menu = true;
        } else if (std::strcmp(argv[i], "--opening") == 0) {
            preview_opening = true;
        }
    }

    UrbzGame game;
    if (!game.init(asset_dir)) {
        std::fprintf(stderr, "Error: no se pudieron cargar los assets desde '%s'\n", asset_dir.c_str());
        return 1;
    }
    if (start_room >= 0) game.set_room(start_room, false);
    if (start_screen == "intro") game.set_screen(GameScreen::INTRO_SPLASH);
    else if (start_screen == "title") game.set_screen(GameScreen::TITLE);
    else if (start_screen == "create") { game.set_screen(GameScreen::CREATE_A_BOD); game.set_cab_phase(0); }
    else if (start_screen == "clothes") { game.set_screen(GameScreen::CREATE_A_BOD); game.set_cab_phase(1); }
    else if (start_screen == "quiz") { game.set_screen(GameScreen::CREATE_A_BOD); game.set_cab_phase(2); }
    else if (start_screen == "name") { game.set_screen(GameScreen::CREATE_A_BOD); game.set_cab_phase(3); }
    else if (start_screen == "cinematic") game.set_screen(GameScreen::INTRO_CINEMATIC);
    else if (start_screen == "minigame") game.set_screen(GameScreen::MINIGAME_WINDOWS);
    else if (start_screen == "play") game.set_screen(GameScreen::PLAYING);
    if (preview_opening) game.force_opening_scene_preview();
    if (preview_dialog) game.force_dialog_preview();
    if (preview_start_menu) game.force_start_menu_preview();

    std::vector<uint32_t> fb(SCREEN_W * SCREEN_H, 0xFF000000u);

    if (!screenshot_path.empty()) {
        InputState dummy{};
        for (int f = 0; f < 10; ++f) game.update(0.05f, dummy);
        game.render(fb.data());
        save_ppm(screenshot_path, fb.data());
        std::printf("Screenshot saved to %s\n", screenshot_path.c_str());
        return 0;
    }

    // Start real Krawall GBA audio thread!
    std::thread audio_thr(win_audio_thread, &game);

    WNDCLASSA wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.lpszClassName = "UrbzPSPWindow";
    wc.hCursor = LoadCursorA(nullptr, IDC_ARROW);
    RegisterClassA(&wc);

    RECT rc = { 0, 0, SCREEN_W * 2, SCREEN_H * 2 };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW & ~WS_THICKFRAME & ~WS_MAXIMIZEBOX, FALSE);

    HWND hwnd = CreateWindowA(
        "UrbzPSPWindow",
        "Los Urbz: Sims en la Ciudad - PSP Edition (480x272)",
        WS_OVERLAPPEDWINDOW & ~WS_THICKFRAME & ~WS_MAXIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, wc.hInstance, nullptr
    );
    ShowWindow(hwnd, SW_SHOW);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = SCREEN_W;
    bmi.bmiHeader.biHeight = -SCREEN_H;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    std::vector<uint32_t> win_fb(SCREEN_W * SCREEN_H);
    bool p_up = false, p_dn = false, p_lt = false, p_rt = false;
    bool p_act = false, p_can = false, p_buy = false, p_st = false, p_q = false, p_e = false, p_sel = false;

    auto last_t = std::chrono::steady_clock::now();
    HDC hdc = GetDC(hwnd);

    while (g_running.load()) {
        MSG msg;
        while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }

        auto now = std::chrono::steady_clock::now();
        float dt = std::chrono::duration<float>(now - last_t).count();
        last_t = now;

        bool k_lt  = key_down('A') || key_down(VK_LEFT);
        bool k_rt  = key_down('D') || key_down(VK_RIGHT);
        bool k_up  = key_down('W') || key_down(VK_UP);
        bool k_dn  = key_down('S') || key_down(VK_DOWN);
        bool k_act = key_down(VK_SPACE) || key_down('Z');
        bool k_st  = key_down(VK_RETURN);
        bool k_can = key_down(VK_ESCAPE) || key_down(VK_BACK) || key_down('X');
        bool k_run = key_down(VK_SHIFT) || key_down('X');
        bool k_buy = key_down('B');
        bool k_q   = key_down('Q');
        bool k_e   = key_down('E');
        bool k_sel = key_down(VK_TAB);

        InputState in{};
        if (k_lt) in.move_x -= 1.0f;
        if (k_rt) in.move_x += 1.0f;
        if (k_up) in.move_y -= 1.0f;
        if (k_dn) in.move_y += 1.0f;
        in.run_held = k_run;

        in.up_pressed     = k_up  && !p_up;
        in.down_pressed   = k_dn  && !p_dn;
        in.left_pressed   = k_lt  && !p_lt;
        in.right_pressed  = k_rt  && !p_rt;
        in.action_pressed = k_act && !p_act;
        in.start_pressed  = k_st  && !p_st;
        in.cancel_pressed = k_can && !p_can;
        in.buy_toggle     = k_buy && !p_buy;
        in.prev_item      = k_q   && !p_q;
        in.next_item      = k_e   && !p_e;
        in.select_pressed = k_sel && !p_sel;

        p_up = k_up; p_dn = k_dn; p_lt = k_lt; p_rt = k_rt;
        p_act = k_act; p_st = k_st; p_can = k_can; p_buy = k_buy; p_q = k_q; p_e = k_e; p_sel = k_sel;

        game.update(dt, in);
        game.render(fb.data());

        for (int i = 0; i < SCREEN_W * SCREEN_H; ++i) {
            uint32_t c = fb[i];
            uint32_t r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF;
            win_fb[i] = (r << 16) | (g << 8) | b;
        }

        StretchDIBits(hdc, 0, 0, SCREEN_W * 2, SCREEN_H * 2,
                      0, 0, SCREEN_W, SCREEN_H,
                      win_fb.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
        Sleep(14);
    }

    if (audio_thr.joinable()) audio_thr.join();
    ReleaseDC(hwnd, hdc);
    return 0;
}
