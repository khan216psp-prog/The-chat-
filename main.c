#include <pspkernel.h>
#include <pspdebug.h>
#include <pspdisplay.h>
#include <pspctrl.h>
#include <psputility.h>
#include <pspwlan.h>
#include <pspnet.h>
#include <pspnet_inet.h>
#include <pspnet_apctl.h>
#include <pspnet_resolver.h>
#include <psprtc.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "qrcodegen.h"

PSP_MODULE_INFO("pspClient", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_MAIN_THREAD_STACK_SIZE_KB(512);
PSP_HEAP_SIZE_KB(-1024);

#define SCREEN_WIDTH  480
#define SCREEN_HEIGHT 272
#define BUF_WIDTH     512
#define SERVER_PORT   8080

static uint8_t qr_code_buf[qrcodegen_BUFFER_LEN_MAX];
static uint8_t qr_temp_buf[qrcodegen_BUFFER_LEN_MAX];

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

void draw_rect(int x, int y, int w, int h, uint32_t color) {
    uint32_t *vram = (uint32_t *)0x44000000;

    for (int dy = 0; dy < h; dy++) {
        int py = y + dy;
        if (py < 0 || py >= SCREEN_HEIGHT) continue;
        for (int dx = 0; dx < w; dx++) {
            int px = x + dx;
            if (px < 0 || px >= SCREEN_WIDTH) continue;
            vram[py * BUF_WIDTH + px] = color;
        }
    }
}

void render_qr_code(const char *url) {
    memset(qr_code_buf, 0, sizeof(qr_code_buf));
    memset(qr_temp_buf, 0, sizeof(qr_temp_buf));

    bool ok = qrcodegen_encodeText(
        url,
        qr_temp_buf,
        qr_code_buf,
        qrcodegen_Ecc_LOW,
        qrcodegen_VERSION_MIN,
        10,
        qrcodegen_Mask_AUTO,
        true
    );
    if (!ok) {
        pspDebugScreenPrintf("QR encode failed!\n");
        return;
    }

    int size = qrcodegen_getSize(qr_code_buf);
    int border = 4;
    int total_modules = size + (border * 2);

    int scale = 224 / total_modules;
    if (scale < 3) scale = 3;

    int qr_px = total_modules * scale;
    int start_x = (SCREEN_WIDTH - qr_px) / 2;
    int start_y = 32 + ((SCREEN_HEIGHT - 32 - qr_px) / 2);

    // Off-white background prevents IPS screen glare on mobile cameras
    draw_rect(start_x, start_y, qr_px, qr_px, 0xFFF2F2F2);

    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            if (qrcodegen_getModule(qr_code_buf, x, y)) {
                draw_rect(
                    start_x + (x + border) * scale,
                    start_y + (y + border) * scale,
                    scale, scale, 0xFF000000
                );
            }
        }
    }
}

int connect_wifi_direct(char *ip_out, size_t ip_len) {
    // Load PSP network modules using the universal sceUtilityLoadModule API
    sceUtilityLoadModule(PSP_MODULE_NET_COMMON);
    sceUtilityLoadModule(PSP_MODULE_NET_INET);

    if (sceNetInit(128 * 1024, 42, 4 * 1024, 42, 4 * 1024) < 0) return -1;
    if (sceNetInetInit() < 0) return -2;
    if (sceNetApctlInit(0x8000, 48) < 0) return -3;

    // Connect to Wi-Fi profile #1 (works automatically in PPSSPP and real PSP saved connection #1)
    if (sceNetApctlConnect(1) < 0) return -4;

    int state = 0;
    int last_state = -1;
    int timeout = 0;

    while (1) {
        sceNetApctlGetState(&state);
        if (state != last_state) {
            pspDebugScreenPrintf("Wi-Fi state: %d...\n", state);
            last_state = state;
        }
        if (state == PSP_NET_APCTL_STATE_GOT_IP) {
            break;
        }
        sceKernelDelayThread(100 * 1000);
        timeout++;
        if (timeout > 150) { // 15-second timeout
            return -5;
        }
    }

    union SceNetApctlInfo info;
    memset(&info, 0, sizeof(info));
    if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_IP, &info) == 0) {
        snprintf(ip_out, ip_len, "%s", info.ip);
        return 0;
    }

    snprintf(ip_out, ip_len, "127.0.0.1");
    return 0;
}

void run_pairing_server(char *token_out, size_t token_max) {
    int server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        pspDebugScreenPrintf("Socket error!\n");
        return;
    }

    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(SERVER_PORT);

    if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        pspDebugScreenPrintf("Bind port 8080 failed!\n");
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

                FILE *f = fopen("token.txt", "w");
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
    pspDebugScreenInit();
    pspDebugScreenSetBackColor(0xFF000000);
    pspDebugScreenSetTextColor(0xFFFFFFFF);

    pspDebugScreenPrintf("Connecting Wi-Fi...\n");

    char ip_addr[32] = {0};
    int wifi_err = connect_wifi_direct(ip_addr, sizeof(ip_addr));
    if (wifi_err < 0) {
        pspDebugScreenPrintf("Wi-Fi failed (code %d)!\nEnable WLAN in PPSSPP or check PSP Wi-Fi slot 1.\n", wifi_err);
        sceKernelDelayThread(5 * 1000 * 1000);
        sceKernelExitGame();
        return 0;
    }

    u64 tick = 0;
    sceRtcGetCurrentTick(&tick);
    int pair_code = 1000 + (int)(tick % 9000);

    char pair_url[128];
    snprintf(pair_url, sizeof(pair_url), "http://%s:%d/pair?code=%d", ip_addr, SERVER_PORT, pair_code);

    pspDebugScreenClear();
    pspDebugScreenPrintf("Scan QR on Android: %s\n", pair_url);

    render_qr_code(pair_url);

    char discord_token[256] = {0};
    run_pairing_server(discord_token, sizeof(discord_token));

    pspDebugScreenClear();
    pspDebugScreenPrintf("Paired! Saved token to token.txt\n");
    sceKernelDelayThread(3 * 1000 * 1000);

    sceKernelExitGame();
    return 0;
}
