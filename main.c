#include <pspkernel.h>
#include <pspdebug.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <pspnet.h>
#include <pspnet_inet.h>
#include <pspnet_apctl.h>
#include <psputility.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

PSP_MODULE_INFO("pspClient", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);

#define printf pspDebugScreenPrintf
#define BRIDGE_IP   "192.168.1.9"
#define BRIDGE_PORT 8080

static int exit_request = 0;

/* Raw PSP sockaddr_in to avoid PSPSDK header conflicts */
struct psp_sockaddr_in {
    uint8_t sin_len;
    uint8_t sin_family;
    uint16_t sin_port;
    uint32_t sin_addr;
    char sin_zero[8];
};

static uint16_t psp_htons(uint16_t v) {
    return (uint16_t)((v << 8) | (v >> 8));
}

static uint32_t psp_inet_addr(const char *ip) {
    unsigned int a = 0, b = 0, c = 0, d = 0;
    sscanf(ip, "%u.%u.%u.%u", &a, &b, &c, &d);
    return (d << 24) | (c << 16) | (b << 8) | a;
}

int exit_callback(int arg1, int arg2, void *common) {
    exit_request = 1;
    return 0;
}

int callback_thread(SceSize args, void *argp) {
    int cbid = sceKernelCreateCallback("Exit Callback", exit_callback, NULL);
    sceKernelRegisterExitCallback(cbid);
    sceKernelSleepThreadCB();
    return 0;
}

void setup_callbacks(void) {
    int thid = sceKernelCreateThread("update_thread", callback_thread, 0x11, 0xFA0, 0, 0);
    if (thid >= 0) sceKernelStartThread(thid, 0, 0);
}

/* =========================================================================
 * Minimal QR Code Generator (Version 4, 33x33 modules, ECC-L, up to 78 chars)
 * Holds full Discord Remote Auth URL: https://discord.com<43-char-fp>
 * ========================================================================= */
#define QR_SIZE 33
static uint8_t qr_grid[QR_SIZE][QR_SIZE];
static uint8_t qr_func[QR_SIZE][QR_SIZE];

static void qr_set_func(int x, int y, int v) {
    if (x >= 0 && x < QR_SIZE && y >= 0 && y < QR_SIZE) {
        qr_grid[y][x] = (uint8_t)v;
        qr_func[y][x] = 1;
    }
}

static void qr_finder(int ox, int oy) {
    for (int dy = -1; dy <= 7; dy++) {
        for (int dx = -1; dx <= 7; dx++) {
            int in_outer = (dx >= 0 && dx <= 6 && dy >= 0 && dy <= 6);
            int in_ring  = (dx == 0 || dx == 6 || dy == 0 || dy == 6);
            int in_core  = (dx >= 2 && dx <= 4 && dy >= 2 && dy <= 4);
            qr_set_func(ox + dx, oy + dy, (in_outer && (in_ring || in_core)) ? 1 : 0);
        }
    }
}

static void qr_align(int cx, int cy) {
    for (int dy = -2; dy <= 2; dy++) {
        for (int dx = -2; dx <= 2; dx++) {
            int v = (abs(dx) == 2 || abs(dy) == 2 || (dx == 0 && dy == 0)) ? 1 : 0;
            qr_set_func(cx + dx, cy + dy, v);
        }
    }
}

static uint8_t gf_mul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    while (b) {
        if (b & 1) r ^= a;
        a = (uint8_t)((a << 1) ^ ((a & 0x80) ? 0x1D : 0));
        b >>= 1;
    }
    return r;
}

static void qr_encode(const char *text) {
    memset(qr_grid, 0, sizeof(qr_grid));
    memset(qr_func, 0, sizeof(qr_func));

    qr_finder(0, 0);
    qr_finder(QR_SIZE - 7, 0);
    qr_finder(0, QR_SIZE - 7);
    qr_align(26, 26);

    for (int i = 8; i < QR_SIZE - 8; i++) {
        qr_set_func(i, 6, (i % 2) == 0);
        qr_set_func(6, i, (i % 2) == 0);
    }
    qr_set_func(8, QR_SIZE - 8, 1);

    /* Reserve format info cells */
    for (int i = 0; i < 9; i++) {
        if (!qr_func[8][i]) qr_func[8][i] = 1;
        if (!qr_func[i][8]) qr_func[i][8] = 1;
    }
    for (int i = 0; i < 8; i++) {
        qr_func[8][QR_SIZE - 1 - i] = 1;
        qr_func[QR_SIZE - 1 - i][8] = 1;
    }

    /* Version 4-L: 80 data codewords + 20 EC codewords = 100 total */
    uint8_t cw[100];
    memset(cw, 0, sizeof(cw));
    int len = (int)strlen(text);
    if (len > 78) len = 78;

    int bit_idx = 0;
    #define PUT_BITS(val, nbits) do { \
        for (int b = (nbits) - 1; b >= 0; b--) { \
            if (((val) >> b) & 1) cw[bit_idx >> 3] |= (uint8_t)(1 << (7 - (bit_idx & 7))); \
            bit_idx++; \
        } \
    } while (0)

    PUT_BITS(0x4, 4);   /* Byte mode */
    PUT_BITS(len, 8);   /* Character count */
    for (int i = 0; i < len; i++) PUT_BITS((uint8_t)text[i], 8);
    PUT_BITS(0x0, 4);   /* Terminator */
    #undef PUT_BITS

    int byte_pos = (bit_idx + 7) >> 3;
    uint8_t pad_bytes[2] = {0xEC, 0x11};
    for (int i = byte_pos; i < 80; i++) cw[i] = pad_bytes[(i - byte_pos) & 1];

    /* Reed-Solomon generator polynomial degree 20 */
    uint8_t gen[21] = {1};
    uint8_t root = 1;
    for (int i = 0; i < 20; i++) {
        for (int j = i + 1; j > 0; j--) {
            gen[j] = (uint8_t)(gen[j] ^ gf_mul(gen[j - 1], root));
        }
        root = gf_mul(root, 2);
    }

    uint8_t rem[20];
    memset(rem, 0, sizeof(rem));
    for (int i = 0; i < 80; i++) {
        uint8_t factor = (uint8_t)(cw[i] ^ rem[0]);
        memmove(rem, rem + 1, 19);
        rem[19] = 0;
        for (int j = 0; j < 20; j++) rem[j] ^= gf_mul(gen[j + 1], factor);
    }
    memcpy(cw + 80, rem, 20);

    /* Zigzag placement with Mask 0 ((x + y) % 2 == 0) */
    int total_bits = 100 * 8;
    int b_ptr = 0;
    int up = 1;
    for (int right = QR_SIZE - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int step = 0; step < QR_SIZE; step++) {
            int y = up ? (QR_SIZE - 1 - step) : step;
            for (int dx = 0; dx < 2; dx++) {
                int x = right - dx;
                if (!qr_func[y][x]) {
                    int bit = 0;
                    if (b_ptr < total_bits) {
                        bit = (cw[b_ptr >> 3] >> (7 - (b_ptr & 7))) & 1;
                        b_ptr++;
                    }
                    if (((x + y) % 2) == 0) bit ^= 1;
                    qr_grid[y][x] = (uint8_t)bit;
                }
            }
        }
        up = !up;
    }

    /* Format string for ECC-L + Mask 0: 0x77C4 (111011111000100) */
    uint16_t fmt = 0x77C4;
    int fx1[15] = {0,1,2,3,4,5,7,8,8,8,8,8,8,8,8};
    int fy1[15] = {8,8,8,8,8,8,8,8,7,5,4,3,2,1,0};
    int fx2[15] = {8,8,8,8,8,8,8,QR_SIZE-8,QR_SIZE-7,QR_SIZE-6,QR_SIZE-5,QR_SIZE-4,QR_SIZE-3,QR_SIZE-2,QR_SIZE-1};
    int fy2[15] = {QR_SIZE-1,QR_SIZE-2,QR_SIZE-3,QR_SIZE-4,QR_SIZE-5,QR_SIZE-6,QR_SIZE-7,8,8,8,8,8,8,8,8};
    for (int i = 0; i < 15; i++) {
        uint8_t bit = (uint8_t)((fmt >> (14 - i)) & 1);
        qr_grid[fy1[i]][fx1[i]] = bit;
        qr_grid[fy2[i]][fx2[i]] = bit;
    }
}

static void draw_qr_on_screen(void) {
    uint32_t *vram = (uint32_t *)0x44000000;
    int scale = 5;
    int quiet = 3;
    int box = (QR_SIZE + quiet * 2) * scale;
    int ox = (480 - box) / 2;
    int oy = (272 - box) / 2 + 12;

    for (int py = 0; py < box; py++) {
        for (int px = 0; px < box; px++) {
            int mx = (px / scale) - quiet;
            int my = (py / scale) - quiet;
            int black = (mx >= 0 && mx < QR_SIZE && my >= 0 && my < QR_SIZE) ? qr_grid[my][mx] : 0;
            vram[(oy + py) * 512 + (ox + px)] = black ? 0xFF000000 : 0xFFFFFFFF;
        }
    }
}

/* =========================================================================
 * PSP Networking & Bridge HTTP Client
 * ========================================================================= */
int init_network(void) {
    sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON);
    sceUtilityLoadNetModule(PSP_NET_MODULE_INET);

    if (sceNetInit(128 * 1024, 42, 4 * 1024, 42, 4 * 1024) < 0) return -1;
    if (sceNetInetInit() < 0) return -2;
    if (sceNetApctlInit(0x8000, 48) < 0) return -3;
    if (sceNetApctlConnect(1) < 0) return -4;

    int state = 0;
    while (!exit_request) {
        sceNetApctlGetState(&state);
        if (state == 4) return 0; /* 4 = GOT_IP */
        sceKernelDelayThread(200 * 1000);
    }
    return -5;
}

int http_request(const char *method, const char *path, const char *body, char *out_buf, int out_size) {
    int sock = sceNetInetSocket(2, 1, 0); /* AF_INET=2, SOCK_STREAM=1 */
    if (sock < 0) return -1;

    struct psp_sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_len = sizeof(addr);
    addr.sin_family = 2;
    addr.sin_port = psp_htons(BRIDGE_PORT);
    addr.sin_addr = psp_inet_addr(BRIDGE_IP);

    if (sceNetInetConnect(sock, (void *)&addr, sizeof(addr)) < 0) {
        sceNetInetClose(sock);
        return -2;
    }

    char req[1024];
    int body_len = body ? (int)strlen(body) : 0;
    int req_len = snprintf(
        req, sizeof(req),
        "%s %s HTTP/1.0\r\n"
        "Host: %s:%d\r\n"
        "Content-Type: application/json\r\n"
        "Content-Length: %d\r\n"
        "Connection: close\r\n\r\n"
        "%s",
        method, path, BRIDGE_IP, BRIDGE_PORT, body_len, body ? body : ""
    );

    sceNetInetSend(sock, req, req_len, 0);

    int total = 0, r = 0;
    while (total < out_size - 1 && (r = sceNetInetRecv(sock, out_buf + total, out_size - 1 - total, 0)) > 0) {
        total += r;
    }
    out_buf[total] = '\0';
    sceNetInetClose(sock);

    char *payload = strstr(out_buf, "\r\n\r\n");
    if (payload) {
        payload += 4;
        memmove(out_buf, payload, strlen(payload) + 1);
    }
    return total;
}

int main(void) {
    setup_callbacks();
    pspDebugScreenInit();
    printf("pspClient Discord: Connecting Wi-Fi...\n");

    if (init_network() < 0) {
        printf("Wi-Fi failed! Check PSP network slot 1.\n");
        sceKernelDelayThread(3 * 1000 * 1000);
        sceKernelExitGame();
        return 0;
    }

    char resp[8192];
    int logged_in = 0;

    /* Step 1: Fetch QR URL and show QR Code until scanned */
    while (!exit_request && !logged_in) {
        pspDebugScreenClear();
        printf("Requesting Discord QR from %s:%d...\n", BRIDGE_IP, BRIDGE_PORT);

        if (http_request("GET", "/qr", NULL, resp, sizeof(resp)) > 0 && strncmp(resp, "https://", 8) == 0) {
            /* Strip trailing newline if any */
            char *nl = strpbrk(resp, "\r\n");
            if (nl) *nl = '\0';

            qr_encode(resp);
            pspDebugScreenClear();
            printf("Scan QR with Discord App (Press O to refresh):\n");

            SceCtrlData pad;
            for (int tick = 0; tick < 60 && !exit_request && !logged_in; tick++) {
                draw_qr_on_screen();
                sceCtrlReadBufferPositive(&pad, 1);
                if (pad.Buttons & PSP_CTRL_CIRCLE) break;

                /* Poll bridge every ~2 seconds to check if scan completed */
                if ((tick % 10) == 0) {
                    char st[256];
                    if (http_request("GET", "/status", NULL, st, sizeof(st)) > 0 && strstr(st, "OK") != NULL) {
                        logged_in = 1;
                    }
                }
                sceKernelDelayThread(200 * 1000);
            }
        } else {
            printf("Bridge offline. Retrying in 2s...\n");
            sceKernelDelayThread(2 * 1000 * 1000);
        }
    }

    /* Step 2: Connected! Chat View & Quick Send */
    pspDebugScreenClear();
    printf("Connected to Discord!\n");
    printf("[X] Refresh Messages   [Square] Send 'Hello from PSP!'\n\n");

    if (http_request("GET", "/messages", NULL, resp, sizeof(resp)) > 0) {
        printf("%s\n", resp);
    }

    SceCtrlData pad;
    while (!exit_request) {
        sceCtrlReadBufferPositive(&pad, 1);

        if (pad.Buttons & PSP_CTRL_CROSS) {
            pspDebugScreenClear();
            printf("[X] Refresh   [Square] Send 'Hello from PSP!'\n\n");
            if (http_request("GET", "/messages", NULL, resp, sizeof(resp)) > 0) {
                printf("%s\n", resp);
            }
            sceKernelDelayThread(300 * 1000);
        }

        if (pad.Buttons & PSP_CTRL_SQUARE) {
            http_request("POST", "/send", "{\"content\":\"Hello from PSP!\"}", resp, sizeof(resp));
            pspDebugScreenClear();
            printf("Message sent! Press [X] to refresh.\n");
            sceKernelDelayThread(300 * 1000);
        }

        sceKernelDelayThread(50 * 1000);
    }

    sceNetApctlTerm();
    sceNetInetTerm();
    sceNetTerm();
    sceKernelExitGame();
    return 0;
}
