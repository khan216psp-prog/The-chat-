#include <pspkernel.h>
#include <pspdebug.h>
#include <pspdisplay.h>
#include <pspgu.h>
#include <pspctrl.h>
#include <psputility.h>
#include <psputility_netconf.h>
#include <pspwlan.h>
#include <pspnet.h>
#include <pspnet_inet.h>
#include <pspnet_apctl.h>
#include <pspnet_resolver.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "qrcodegen.h"

PSP_MODULE_INFO("pspClient", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(-1024);

#define SCREEN_WIDTH  480
#define SCREEN_HEIGHT 272
#define BUF_WIDTH     512
#define SERVER_PORT   8080

static unsigned int __attribute__((aligned(16))) gu_list[262144];

int exit_callback(int arg1, int arg2, void *common) {
    sceKernelExitGame();
    return 0;
}

int CallbackThread(SceSize args, void *argp) {
    int cbid = sceKernelCreateCallback("Exit Callback", exit_callback, NULL);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}

void SetupCallbacks(void) {
    int thid = sceKernelCreateThread("update_thread", CallbackThread, 0x11, 0xFA0, 0, 0);
    if (thid >= 0) sceKernelStartThread(thid, 0, 0);
}

// Initialize GU so Sony system dialogs (sceUtilityNetconf) don't crash on null GU state
void init_gu(void) {
    sceGuInit();
    sceGuStart(GU_DIRECT, gu_list);
    sceGuDrawBuffer(GU_PSM_8888, (void *)0, BUF_WIDTH);
    sceGuDispBuffer(SCREEN_WIDTH, SCREEN_HEIGHT, (void *)0x88000, BUF_WIDTH);
    sceGuDepthBuffer((void *)0x110000, BUF_WIDTH);
    sceGuOffset(2048 - (SCREEN_WIDTH / 2), 2048 - (SCREEN_HEIGHT / 2));
    sceGuViewport(2048, 2048, SCREEN_WIDTH, SCREEN_HEIGHT);
    sceGuScissor(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuFinish();
    sceGuSync(0, 0);
    sceDisplayWaitVblankStart();
    sceGuDisplay(GU_TRUE);
}

void draw_rect(int x, int y, int w, int h, uint32_t color) {
    uint32_t *vram = (uint32_t *)0x44000000;

    for (int dy = 0; dy < h; dy++) {
        if (y + dy < 0 || y + dy >= SCREEN_HEIGHT) continue;
        for (int dx = 0; dx < w; dx++) {
            if (x + dx < 0 || x + dx >= SCREEN_WIDTH) continue;
            vram[(y + dy) * BUF_WIDTH + (x + dx)] = color;
        }
    }
}

void render_qr_code(const char *url) {
    uint8_t qrcode[qrcodegen_BUFFER_LEN_MAX];
    uint8_t tempBuffer[qrcodegen_BUFFER_LEN_MAX];

    bool ok = qrcodegen_encodeText(
        url, tempBuffer, qrcode,
        qrcodegen_Ecc_LOW,
        qrcodegen_VERSION_MIN, qrcodegen_VERSION_MAX,
        qrcodegen_Mask_AUTO, true
    );
    if (!ok) return;

    int size = qrcodegen_getSize(qrcode);
    int border = 4;
    int total_modules = size + (border * 2);

    int scale = 200 / total_modules;
    if (scale < 3) scale = 3;

    int qr_px = total_modules * scale;
    int start_x = (SCREEN_WIDTH - qr_px) / 2;
    int start_y = (SCREEN_HEIGHT - qr_px) / 2 + 16;

    draw_rect(start_x, start_y, qr_px, qr_px, 0xFFFFFFFF);

    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            if (qrcodegen_getModule(qrcode, x, y)) {
                draw_rect(
                    start_x + (x + border) * scale,
                    start_y + (y + border) * scale,
                    scale, scale, 0xFF000000
                );
            }
        }
    }
}

int connect_wifi_dialog(char *ip_out, size_t ip_len) {
    if (sceWlanGetSwitchState() != 1) {
        pspDebugScreenPrintf("WLAN switch is OFF! Turn it ON and restart.\n");
        sceKernelDelayThread(4 * 1000 * 1000);
        return -1;
    }

    sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON);
    sceUtilityLoadNetModule(PSP_NET_MODULE_INET);

    sceNetInit(128 * 1024, 42, 4 * 1024, 42, 4 * 1024);
    sceNetInetInit();
    sceNetApctlInit(0x8000, 48);

    pspUtilityNetconfData data;
    memset(&data, 0, sizeof(data));
    data.base.size = sizeof(data);
    data.base.language = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
    data.base.buttonSwap = PSP_UTILITY_ACCEPT_CROSS;
    data.base.graphicsThread = 17;
    data.base.accessThread = 19;
    data.base.fontThread = 18;
    data.base.soundThread = 16;
    data.action = PSP_NETCONF_ACTION_CONNECTAP;

    sceUtilityNetconfInitStart(&data);

    int done = 0;
    while (!done) {
        sceGuStart(GU_DIRECT, gu_list);
        sceGuClearColor(0xFF000000);
        sceGuClear(GU_COLOR_BUFFER_BIT);
        sceGuFinish();
        sceGuSync(0, 0);

        switch (sceUtilityNetconfGetStatus()) {
            case PSP_UTILITY_DIALOG_VISIBLE:
                sceUtilityNetconfUpdate(1);
                break;
            case PSP_UTILITY_DIALOG_QUIT:
                sceUtilityNetconfShutdownStart();
                break;
            case PSP_UTILITY_DIALOG_NONE:
                done = 1;
                break;
            default:
                break;
        }
        sceDisplayWaitVblankStart();
        sceGuSwapBuffers();
    }

    int state = 0;
    sceNetApctlGetState(&state);
    if (state != PSP_NET_APCTL_STATE_GOT_IP) {
        return -1;
    }

    union SceNetApctlInfo info;
    if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_IP, &info) == 0) {
        snprintf(ip_out, ip_len, "%s", info.ip);
        return 0;
    }
    return -1;
}

void run_pairing_server(const char *expected_code, char *token_out, size_t token_max) {
    (void)expected_code;
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) return;

    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(SERVER_PORT);

    if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(server_fd);
        return;
    }
    listen(server_fd, 2);

    char req[2048];
    while (1) {
        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);
        int client_fd = accept(server_fd, (struct sockaddr *)&client_addr, &client_len);
        if (client_fd < 0) continue;

        int n = recv(client_fd, req, sizeof(req) - 1, 0);
        if (n > 0) {
            req[n] = '\0';

            char *tok_ptr = strstr(req, "GET /submit?token=");
            if (tok_ptr) {
                tok_ptr += strlen("GET /submit?token=");
                char *end = strpbrk(tok_ptr, " &\r\n");
                if (end) *end = '\0';

                snprintf(token_out, token_max, "%s", tok_ptr);

                const char *ok_resp =
                    "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nConnection: close\r\n\r\n"
                    "<html><body style='background:#23272A;color:#fff;font-family:sans-serif;text-align:center;padding:40px;'>"
                    "<h2>Paired! Check your PSP screen.</h2></body></html>";
                send(client_fd, ok_resp, strlen(ok_resp), 0);

                FILE *f = fopen("ms0:/PSP/GAME/pspClient/token.txt", "w");
                if (f) {
                    fprintf(f, "%s", token_out);
                    fclose(f);
                }
                close(client_fd);
                break;
            }

            const char *html_response =
                "HTTP/1.1 200 OK\r\n"
                "Content-Type: text/html; charset=UTF-8\r\n"
                "Connection: close\r\n\r\n"
                "<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
                "<title>PSP Discord Pair</title></head>"
                "<body style='background:#313338;color:#fff;font-family:sans-serif;text-align:center;padding:30px;'>"
                "<h2>PSP Discord Hardware Link</h2>"
                "<form action='/submit' method='GET'>"
                "<input type='text' name='token' placeholder='Paste Discord Token' required style='padding:12px;width:85%;border-radius:6px;border:none;'><br><br>"
                "<button type='submit' style='padding:12px 24px;background:#5865F2;color:#fff;border:none;border-radius:6px;font-weight:bold;'>Pair PSP</button>"
                "</form></body></html>";

            send(client_fd, html_response, strlen(html_response), 0);
        }
        close(client_fd);
    }
    close(server_fd);
}

int main(void) {
    SetupCallbacks();
    init_gu();
    pspDebugScreenInitEx((void *)0x44000000, PSP_DISPLAY_PIXEL_FORMAT_8888, 0);
    pspDebugScreenSetBackColor(0xFF000000);
    pspDebugScreenSetTextColor(0xFFFFFFFF);

    char ip_addr[32] = {0};
    if (connect_wifi_dialog(ip_addr, sizeof(ip_addr)) < 0) {
        pspDebugScreenClear();
        pspDebugScreenPrintf("Wi-Fi connection cancelled or failed.\nExiting in 3 seconds...");
        sceKernelDelayThread(3 * 1000 * 1000);
        sceKernelExitGame();
        return 0;
    }

    // Switch display back to buffer 0 (0x44000000) after GU dialog finishes
    sceDisplaySetFrameBuf((void *)0x44000000, BUF_WIDTH, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_IMMEDIATE);

    srand(time(NULL));
    int pair_code = 1000 + (rand() % 9000);
    char code_str[8];
    snprintf(code_str, sizeof(code_str), "%d", pair_code);

    char pair_url[128];
    snprintf(pair_url, sizeof(pair_url), "http://%s:%d/pair?code=%d", ip_addr, SERVER_PORT, pair_code);

    pspDebugScreenClear();
    pspDebugScreenPrintf("Scan QR on Android to connect PSP Discord:\n");
    pspDebugScreenPrintf("URL: %s\n", pair_url);

    render_qr_code(pair_url);

    char discord_token[256] = {0};
    run_pairing_server(code_str, discord_token, sizeof(discord_token));

    pspDebugScreenClear();
    pspDebugScreenPrintf("Paired! Saved token to ms0:/PSP/GAME/pspClient/token.txt\n");
    sceKernelDelayThread(3 * 1000 * 1000);

    sceKernelExitGame();
    return 0;
}
