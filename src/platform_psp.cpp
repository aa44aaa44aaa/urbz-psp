#include "urbz_game.h"

#include <pspaudio.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <pspge.h>
#include <pspkernel.h>
#include <psprtc.h>

#include <cstring>
#include <vector>

PSP_MODULE_INFO("URBZ_PSP", 0, 3, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(-1024);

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

int main() {
    setup_callbacks();

    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);

    constexpr int BUF_STRIDE = 512;
    constexpr size_t FB_BYTES = BUF_STRIDE * SCREEN_H * 4;
    uint8_t* vram_base = reinterpret_cast<uint8_t*>(sceGeEdramGetAddr());
    uint32_t* vram_buf[2] = {
        reinterpret_cast<uint32_t*>(vram_base),
        reinterpret_cast<uint32_t*>(vram_base + FB_BYTES),
    };
    int cur_buf = 0;

    sceDisplaySetMode(0, SCREEN_W, SCREEN_H);
    sceDisplaySetFrameBuf(vram_buf[0], BUF_STRIDE, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_IMMEDIATE);

    UrbzGame game;
    if (!game.init("assets/psp_pack", "urbz_save.dat")) {
        sceKernelExitGame();
        return 1;
    }
    g_game_ptr = &game;

    int audio_thid = sceKernelCreateThread("urbz_audio", psp_audio_thread, 0x12, 0x4000, 0, nullptr);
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

        game.update(dt, in);
        game.render(fb.data());

        int back = 1 - cur_buf;
        uint32_t* dst = vram_buf[back];
        for (int y = 0; y < SCREEN_H; ++y) {
            std::memcpy(dst + y * BUF_STRIDE, fb.data() + y * SCREEN_W, SCREEN_W * 4);
        }
        sceKernelDcacheWritebackAll();

        sceDisplayWaitVblankStart();
        sceDisplaySetFrameBuf(vram_buf[back], BUF_STRIDE, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_NEXTFRAME);
        cur_buf = back;
    }

    g_game_ptr = nullptr;
    sceKernelExitGame();
    return 0;
}
