#include "urbz_game.h"

#include <pspaudio.h>
#include <pspctrl.h>
#include <pspdebug.h>
#include <pspdisplay.h>
#include <pspge.h>
#include <pspkernel.h>
#include <psppower.h>
#include <psprtc.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

PSP_MODULE_INFO("URBZ_PSP", 0, 3, 1);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_MAIN_THREAD_STACK_SIZE_KB(256);
PSP_HEAP_SIZE_KB(-2048);

static volatile int g_running = 1;
static UrbzGame* g_game_ptr = nullptr;

static int exit_callback(int, int, void*) {
    g_running = 0;
    return 0;
}

static int callback_thread(SceSize, void*) {
    int cbid = sceKernelCreateCallback("Exit Callback", exit_callback, nullptr);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}

// Dedicated PSP hardware audio thread (sceAudio outputs native 44100 Hz stereo 16-bit!)
static int psp_audio_thread(SceSize, void*) {
    constexpr int FRAMES = 1024;
    int ch = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, FRAMES, PSP_AUDIO_FORMAT_STEREO);
    if (ch < 0) return 0;

    static int16_t buf[2][FRAMES * 2] __attribute__((aligned(64)));
    int cur = 0;

    while (g_running) {
        if (g_game_ptr) {
            g_game_ptr->mix_audio(buf[cur], FRAMES, 44100);
        } else {
            std::memset(buf[cur], 0, sizeof(buf[cur]));
        }
        sceAudioOutputBlocking(ch, PSP_AUDIO_VOLUME_MAX, buf[cur]);
        cur ^= 1;
    }

    sceAudioChRelease(ch);
    return 0;
}

static void setup_callbacks() {
    int thid = sceKernelCreateThread("update_thread", callback_thread, 0x11, 0xFA0, 0, nullptr);
    if (thid >= 0) sceKernelStartThread(thid, 0, nullptr);
}

static void psp_loading_progress(const char* msg, int pct) {
    pspDebugScreenSetXY(2, 6);
    pspDebugScreenSetTextColor(0x00FFFFFF);
    pspDebugScreenPrintf("[%3d%%] %-46s", pct, msg);

    pspDebugScreenSetXY(2, 8);
    pspDebugScreenSetTextColor(0x00FFCC66);
    int bars = (pct * 40) / 100;
    pspDebugScreenPrintf("[");
    for (int i = 0; i < 40; ++i) pspDebugScreenPrintf(i < bars ? "#" : ".");
    pspDebugScreenPrintf("]");
}

int main() {
    // Run real PSP at full 333 MHz CPU / 166 MHz bus for locked 60 FPS!
    scePowerSetClockFrequency(333, 333, 166);
    setup_callbacks();

    // Show immediate loading screen on real PSP (never black screen while reading Memory Stick!)
    pspDebugScreenInit();
    pspDebugScreenSetBackColor(0x00381020);
    pspDebugScreenClear();
    pspDebugScreenSetXY(2, 2);
    pspDebugScreenSetTextColor(0x0066E8FF);
    pspDebugScreenPrintf("LOS URBZ: SIMS EN LA CIUDAD - PSP EDITION (480x272)");
    pspDebugScreenSetXY(2, 4);
    pspDebugScreenSetTextColor(0x00E0C8FF);
    pspDebugScreenPrintf("Cargando datos desde Memory Stick...");

    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);

    std::unique_ptr<UrbzGame> game(new UrbzGame());
    if (!game->init("assets/psp_pack", "urbz_save.dat", psp_loading_progress)) {
        pspDebugScreenSetXY(2, 12);
        pspDebugScreenSetTextColor(0x005555FF);
        pspDebugScreenPrintf("ERROR: No se encontro 'assets/psp_pack/fonts/'!");
        pspDebugScreenSetXY(2, 14);
        pspDebugScreenSetTextColor(0x00FFFFFF);
        pspDebugScreenPrintf("Copia la carpeta completa URBZ_PSP a ms0:/PSP/GAME/URBZ_PSP/");
        pspDebugScreenSetXY(2, 16);
        pspDebugScreenPrintf("Pulsa cualquier boton para salir...");
        SceCtrlData pad{};
        while (g_running) {
            sceCtrlReadBufferPositive(&pad, 1);
            if (pad.Buttons != 0) break;
            sceDisplayWaitVblankStart();
        }
        sceKernelExitGame();
        return 1;
    }

    // Switch cleanly from debug screen to double-buffered 480x272 VRAM (cached + writebackRange = 4x faster!)
    constexpr int BUF_STRIDE = 512;
    constexpr size_t FB_BYTES = BUF_STRIDE * SCREEN_H * 4;
    uintptr_t vram_raw = reinterpret_cast<uintptr_t>(sceGeEdramGetAddr());
    uint32_t* vram_disp[2] = {
        reinterpret_cast<uint32_t*>(vram_raw),
        reinterpret_cast<uint32_t*>(vram_raw + FB_BYTES),
    };
    std::memset(vram_disp[0], 0, FB_BYTES);
    std::memset(vram_disp[1], 0, FB_BYTES);
    sceKernelDcacheWritebackRange(vram_disp[0], FB_BYTES * 2);

    int cur_buf = 0;
    sceDisplaySetMode(0, SCREEN_W, SCREEN_H);
    sceDisplaySetFrameBuf(vram_disp[0], BUF_STRIDE, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_IMMEDIATE);

    g_game_ptr = game.get();
    int audio_thid = sceKernelCreateThread("urbz_audio", psp_audio_thread, 0x18, 0x4000, THREAD_ATTR_USER, nullptr);
    if (audio_thid >= 0) sceKernelStartThread(audio_thid, 0, nullptr);

    std::vector<uint32_t> fb(SCREEN_W * SCREEN_H, 0xFF000000u);

    uint32_t prev_buttons = 0;
    bool prev_a_up = false, prev_a_dn = false, prev_a_lt = false, prev_a_rt = false;
    u64 prev_tick = 0;
    sceRtcGetCurrentTick(&prev_tick);
    const double tick_res = static_cast<double>(sceRtcGetTickResolution());

    while (g_running) {
        u64 now_tick = 0;
        sceRtcGetCurrentTick(&now_tick);
        float dt = static_cast<float>((now_tick - prev_tick) / tick_res);
        prev_tick = now_tick;
        if (dt < 0.0f || dt > 0.1f) dt = 0.016f;

        SceCtrlData pad{};
        sceCtrlPeekBufferPositive(&pad, 1);

        InputState in{};
        float ax = (static_cast<int>(pad.Lx) - 128) / 128.0f;
        float ay = (static_cast<int>(pad.Ly) - 128) / 128.0f;
        if (ax * ax + ay * ay > 0.04f) {
            in.move_x = ax;
            in.move_y = ay;
        }
        if (pad.Buttons & PSP_CTRL_LEFT)  in.move_x = -1.0f;
        if (pad.Buttons & PSP_CTRL_RIGHT) in.move_x =  1.0f;
        if (pad.Buttons & PSP_CTRL_UP)    in.move_y = -1.0f;
        if (pad.Buttons & PSP_CTRL_DOWN)  in.move_y =  1.0f;
        in.run_held = ((pad.Buttons & (PSP_CTRL_SQUARE | PSP_CTRL_CIRCLE)) != 0);

        bool a_up = ay < -0.58f;
        bool a_dn = ay >  0.58f;
        bool a_lt = ax < -0.58f;
        bool a_rt = ax >  0.58f;

        uint32_t pressed = pad.Buttons & ~prev_buttons;
        prev_buttons = pad.Buttons;

        in.up_pressed     = ((pressed & PSP_CTRL_UP) != 0)    || (a_up && !prev_a_up);
        in.down_pressed   = ((pressed & PSP_CTRL_DOWN) != 0)  || (a_dn && !prev_a_dn);
        in.left_pressed   = ((pressed & PSP_CTRL_LEFT) != 0)  || (a_lt && !prev_a_lt);
        in.right_pressed  = ((pressed & PSP_CTRL_RIGHT) != 0) || (a_rt && !prev_a_rt);
        in.action_pressed = (pressed & PSP_CTRL_CROSS) != 0;
        in.cancel_pressed = (pressed & PSP_CTRL_CIRCLE) != 0;
        in.buy_toggle     = (pressed & PSP_CTRL_TRIANGLE) != 0;
        in.start_pressed  = (pressed & PSP_CTRL_START) != 0;
        in.prev_item      = (pressed & PSP_CTRL_LTRIGGER) != 0;
        in.next_item      = (pressed & PSP_CTRL_RTRIGGER) != 0;
        in.select_pressed = (pressed & PSP_CTRL_SELECT) != 0;

        prev_a_up = a_up; prev_a_dn = a_dn; prev_a_lt = a_lt; prev_a_rt = a_rt;

        game->update(dt, in);
        game->render(fb.data());

        int back = 1 - cur_buf;
        uint32_t* dst = vram_disp[back];
        const uint32_t* src = fb.data();
        for (int y = 0; y < SCREEN_H; ++y) {
            std::memcpy(dst + y * BUF_STRIDE, src + y * SCREEN_W, SCREEN_W * 4);
        }
        sceKernelDcacheWritebackRange(dst, FB_BYTES);

        sceDisplayWaitVblankStart();
        sceDisplaySetFrameBuf(vram_disp[back], BUF_STRIDE, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_NEXTFRAME);
        cur_buf = back;
    }

    g_game_ptr = nullptr;
    if (audio_thid >= 0) sceKernelWaitThreadEnd(audio_thid, nullptr);
    sceKernelExitGame();
    return 0;
}
