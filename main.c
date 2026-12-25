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

PSP_MODULE_INFO("pspClient", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_HEAP_SIZE_KB(-1024);

#define SCREEN_WIDTH  480
#define SCREEN_HEIGHT 272
#define BUF_WIDTH     512
#define SERVER_PORT   8080

// PSP native non-blocking socket option (avoids fcntl & select headers)
#ifndef SO_NBIO
#define SO_NBIO 0x1009
#endif

#define QR_SIZE 29
static uint8_t qr_modules[QR_SIZE][QR_SIZE];
static uint8_t qr_is_func[QR_SIZE][QR_SIZE];
static volatile int g_running = 1;

int exit_callback(int arg1, int arg2, void *common) {
    g_running = 0;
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

static void qr_set_func(int x, int y, int dark) {
    if (x >= 0 && x < QR_SIZE && y >= 0 && y < QR_SIZE) {
        qr_modules[y][x] = dark ? 1 : 0;
        qr_is_func[y][x] = 1;
    }
}

static void qr_draw_finder(int cx, int cy) {
    for (int dy = -4; dy <= 4; dy++) {
        for (int dx = -4; dx <= 4; dx++) {
            int dist = (abs(dx) > abs(dy)) ? abs(dx) : abs(dy);
            qr_set_func(cx + dx, cy + dy, (dist != 2 && dist != 4) ? 1 : 0);
        }
    }
}

static void qr_draw_align(int cx, int cy) {
    for (int dy = -2; dy <= 2; dy++) {
        for (int dx = -2; dx <= 2; dx++) {
            int dist = (abs(dx) > abs(dy)) ? abs(dx) : abs(dy);
            qr_set_func(cx + dx, cy + dy, (dist != 1) ? 1 : 0);
        }
    }
}

static uint8_t gf_mul(uint8_t x, uint8_t y) {
    uint8_t z = 0;
    for (int i = 7; i >= 0; i--) {
        z = (z << 1) ^ ((z >> 7) * 0x11D);
        z ^= ((y >> i) & 1) * x;
    }
    return z;
}

void generate_qr_v3(const char *text) {
    memset(qr_modules, 0, sizeof(qr_modules));
    memset(qr_is_func, 0, sizeof(qr_is_func));

    qr_draw_finder(3, 3);
    qr_draw_finder(QR_SIZE - 4, 3);
    qr_draw_finder(3, QR_SIZE - 4);
    qr_draw_align(22, 22);

    for (int i = 0; i < QR_SIZE; i++) {
        if (!qr_is_func[6][i]) qr_set_func(i, 6, (i % 2 == 0));
        if (!qr_is_func[i][6]) qr_set_func(6, i, (i % 2 == 0));
    }

    for (int i = 0; i < 9; i++) {
        if (i != 6) {
            qr_is_func[8][i] = 1;
            qr_is_func[i][8] = 1;
        }
    }
    for (int i = 0; i < 8; i++) {
        qr_is_func[8][QR_SIZE - 1 - i] = 1;
        qr_is_func[QR_SIZE - 1 - i][8] = 1;
    }
    qr_set_func(8, QR_SIZE - 8, 1);

    uint8_t codewords[70];
    memset(codewords, 0, sizeof(codewords));

    int len = (int)strlen(text);
    if (len > 53) len = 53;

    uint8_t bits[55 * 8];
    memset(bits, 0, sizeof(bits));
    int bit_pos = 0;

    bits[bit_pos++] = 0; bits[bit_pos++] = 1; bits[bit_pos++] = 0; bits[bit_pos++] = 0;
    for (int i = 7; i >= 0; i--) bits[bit_pos++] = (len >> i) & 1;
    for (int c = 0; c < len; c++) {
        uint8_t ch = (uint8_t)text[c];
        for (int i = 7; i >= 0; i--) bits[bit_pos++] = (ch >> i) & 1;
    }
    for (int i = 0; i < 4 && bit_pos < 55 * 8; i++) bits[bit_pos++] = 0;

    for (int i = 0; i < 55; i++) {
        uint8_t b = 0;
        for (int j = 0; j < 8; j++) b = (b << 1) | bits[i * 8 + j];
        codewords[i] = b;
    }
    int used_bytes = (bit_pos + 7) / 8;
    for (int i = used_bytes; i < 55; i++) {
        codewords[i] = ((i - used_bytes) % 2 == 0) ? 0xEC : 0x11;
    }

    uint8_t gen[16] = {1};
    uint8_t root = 1;
    for (int i = 0; i < 15; i++) {
        for (int j = i + 1; j > 0; j--) {
            gen[j] = gen[j - 1] ^ gf_mul(gen[j], root);
        }
        gen[0] = gf_mul(gen[0], root);
        root = gf_mul(root, 0x02);
    }

    uint8_t rem[15];
    memset(rem, 0, sizeof(rem));
    for (int i = 0; i < 55; i++) {
        uint8_t factor = codewords[i] ^ rem[0];
        memmove(rem, rem + 1, 14);
        rem[14] = 0;
        for (int j = 0; j < 15; j++) {
            rem[j] ^= gf_mul(gen[14 - j], factor);
        }
    }
    memcpy(codewords + 55, rem, 15);

    int total_bits = 70 * 8;
    int bit_idx = 0;
    int upward = 1;

    for (int right = QR_SIZE - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < QR_SIZE; vert++) {
            int y = upward ? (QR_SIZE - 1 - vert) : vert;
            for (int j = 0; j < 2; j++) {
                int x = right - j;
                if (!qr_is_func[y][x]) {
                    int bit = 0;
                    if (bit_idx < total_bits) {
                        bit = (codewords[bit_idx >> 3] >> (7 - (bit_idx & 7))) & 1;
                        bit_idx++;
                    }
                    if (((x + y) & 1) == 0) bit ^= 1;
                    qr_modules[y][x] = bit;
                }
            }
        }
        upward ^= 1;
    }

    uint16_t fmt = 0x77C4;
    for (int i = 0; i < 6; i++) qr_modules[8][i] = (fmt >> (14 - i)) & 1;
    qr_modules[8][7] = (fmt >> 8) & 1;
    qr_modules[8][8] = (fmt >> 7) & 1;
    qr_modules[7][8] = (fmt >> 6) & 1;
    for (int i = 0; i < 6; i++) qr_modules[5 - i][8] = (fmt >> (5 - i)) & 1;

    for (int i = 0; i < 8; i++) qr_modules[8][QR_SIZE - 1 - i] = (fmt >> i) & 1;
    for (int i = 0; i < 7; i++) qr_modules[QR_SIZE - 7 + i][8] = (fmt >> (14 - i)) & 1;
}

void render_qr_code(const char *url) {
    generate_qr_v3(url);

    int border = 4;
    int total_modules = QR_SIZE + (border * 2);
    int scale = 6;

    int qr_px = total_modules * scale;
    int start_x = (SCREEN_WIDTH - qr_px) / 2;
    int start_y = 32 + ((SCREEN_HEIGHT - 32 - qr_px) / 2);

    draw_rect(start_x, start_y, qr_px, qr_px, 0xFFFFFFFF);

    for (int y = 0; y < QR_SIZE; y++) {
        for (int x = 0; x < QR_SIZE; x++) {
            if (qr_modules[y][x]) {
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
    sceUtilityLoadModule(PSP_MODULE_NET_COMMON);
    sceUtilityLoadModule(PSP_MODULE_NET_INET);

    if (sceNetInit(128 * 1024, 42, 4 * 1024, 42, 4 * 1024) < 0) return -1;
    if (sceNetInetInit() < 0) return -2;
    if (sceNetApctlInit(0x8000, 48) < 0) return -3;

    if (sceNetApctlConnect(1) < 0) return -4;

    int state = 0;
    int last_state = -1;
    int timeout = 0;

    while (g_running) {
        sceNetApctlGetState(&state);
        if (state != last_state) {
            pspDebugScreenPrintf("Wi-Fi state: %d...\n", state);
            sceDisplayWaitVblankStart();
            last_state = state;
        }
        if (state == PSP_NET_APCTL_STATE_GOT_IP) break;
        sceDisplayWaitVblankStart();
        if (++timeout > 900) return -5; // ~15 seconds at 60fps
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
    int server_fd = sceNetInetSocket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) return;

    int opt = 1;
    sceNetInetSetsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    // Set non-blocking mode using PSP native SO_NBIO (0x1009)
    int nbio = 1;
    sceNetInetSetsockopt(server_fd, SOL_SOCKET, SO_NBIO, &nbio, sizeof(nbio));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(SERVER_PORT);

    if (sceNetInetBind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        sceNetInetClose(server_fd);
        return;
    }
    sceNetInetListen(server_fd, 2);

    SceCtrlData pad;
    char req[2048];

    while (g_running) {
        sceCtrlPeekBufferPositive(&pad, 1);
        if (pad.Buttons & PSP_CTRL_START) {
            break;
        }

        struct sockaddr_in client_addr;
        socklen_t client_len = sizeof(client_addr);
        int client_fd = sceNetInetAccept(server_fd, (struct sockaddr *)&client_addr, &client_len);
        if (client_fd < 0) {
            sceDisplayWaitVblankStart();
            continue;
        }

        // Put accepted client socket back in blocking mode for clean recv/send
        int block = 0;
        sceNetInetSetsockopt(client_fd, SOL_SOCKET, SO_NBIO, &block, sizeof(block));

        int n = sceNetInetRecv(client_fd, req, sizeof(req) - 1, 0);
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
                sceNetInetSend(client_fd, ok_resp, strlen(ok_resp), 0);

                FILE *f = fopen("token.txt", "w");
                if (f) {
                    fprintf(f, "%s", token_out);
                    fclose(f);
                }
                sceNetInetClose(client_fd);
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

            sceNetInetSend(client_fd, html_response, strlen(html_response), 0);
        }
        sceNetInetClose(client_fd);
    }
    sceNetInetClose(server_fd);
}

int main(void) {
    SetupCallbacks();

    // Explicitly initialize display mode & VRAM framebuffer so Vulkan/OpenGL/PSP LCD renders immediately
    sceDisplaySetMode(0, SCREEN_WIDTH, SCREEN_HEIGHT);
    sceDisplaySetFrameBuf((void *)0x44000000, BUF_WIDTH, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_IMMEDIATE);

    pspDebugScreenInit();
    pspDebugScreenSetBackColor(0xFF000000);
    pspDebugScreenSetTextColor(0xFFFFFFFF);

    pspDebugScreenPrintf("Connecting Wi-Fi...\n");
    sceDisplayWaitVblankStart();

    char ip_addr[32] = {0};
    int wifi_err = connect_wifi_direct(ip_addr, sizeof(ip_addr));
    if (wifi_err < 0 || !g_running) {
        pspDebugScreenPrintf("Wi-Fi failed (code %d)!\n", wifi_err);
        sceKernelDelayThread(2 * 1000 * 1000);
        sceKernelExitGame();
        return 0;
    }

    u64 tick = 0;
    sceRtcGetCurrentTick(&tick);
    int pair_code = 1000 + (int)(tick % 9000);

    char pair_url[64];
    snprintf(pair_url, sizeof(pair_url), "http://%s:%d/pair?c=%d", ip_addr, SERVER_PORT, pair_code);

    pspDebugScreenClear();
    pspDebugScreenPrintf("Scan QR (START to exit): %s\n", pair_url);

    render_qr_code(pair_url);
    sceDisplayWaitVblankStart();

    char discord_token[256] = {0};
    run_pairing_server(discord_token, sizeof(discord_token));

    if (g_running && discord_token[0] != '\0') {
        pspDebugScreenClear();
        pspDebugScreenPrintf("Paired! Saved token to token.txt\n");
        sceKernelDelayThread(2 * 1000 * 1000);
    }

    if (g_running) {
        sceKernelExitGame();
    } else {
        sceKernelSleepThread();
    }
    return 0;
}
