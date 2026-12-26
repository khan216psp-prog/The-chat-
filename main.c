#include <pspkernel.h>
#include <pspdebug.h>
#include <pspdisplay.h>
#include <pspgu.h>
#include <pspctrl.h>
#include <psputility.h>
#include <psputility_osk.h>
#include <pspwlan.h>
#include <pspnet.h>
#include <pspnet_inet.h>
#include <pspnet_apctl.h>
#include <pspnet_resolver.h>
#include <psprtc.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include <mbedtls/ssl.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/pk.h>
#include <mbedtls/rsa.h>
#include <mbedtls/sha256.h>
#include <mbedtls/base64.h>

PSP_MODULE_INFO("pspClient", 0, 3, 5);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_MAIN_THREAD_STACK_SIZE_KB(512);
PSP_HEAP_SIZE_KB(-2048);

#define SCREEN_WIDTH  480
#define SCREEN_HEIGHT 272
#define BUF_WIDTH     512

static unsigned int __attribute__((aligned(16))) gu_list[262144];
static volatile int g_running = 1;

// ============================================================================
// STANDALONE QR VERSION 4-L (33x33) ENCODER (MIPS-SAFE, STATIC MEMORY)
// ============================================================================
#define QR_SIZE 33
static uint8_t qr_modules[QR_SIZE][QR_SIZE];
static uint8_t qr_is_func[QR_SIZE][QR_SIZE];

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

void generate_qr_v4(const char *text) {
    memset(qr_modules, 0, sizeof(qr_modules));
    memset(qr_is_func, 0, sizeof(qr_is_func));

    qr_draw_finder(3, 3);
    qr_draw_finder(QR_SIZE - 4, 3);
    qr_draw_finder(3, QR_SIZE - 4);
    qr_draw_align(26, 26);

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

    uint8_t codewords[100];
    memset(codewords, 0, sizeof(codewords));

    int len = (int)strlen(text);
    if (len > 78) len = 78;

    uint8_t bits[80 * 8];
    memset(bits, 0, sizeof(bits));
    int bit_pos = 0;

    bits[bit_pos++] = 0; bits[bit_pos++] = 1; bits[bit_pos++] = 0; bits[bit_pos++] = 0;
    for (int i = 7; i >= 0; i--) bits[bit_pos++] = (len >> i) & 1;
    for (int c = 0; c < len; c++) {
        uint8_t ch = (uint8_t)text[c];
        for (int i = 7; i >= 0; i--) bits[bit_pos++] = (ch >> i) & 1;
    }
    for (int i = 0; i < 4 && bit_pos < 80 * 8; i++) bits[bit_pos++] = 0;

    for (int i = 0; i < 80; i++) {
        uint8_t b = 0;
        for (int j = 0; j < 8; j++) b = (b << 1) | bits[i * 8 + j];
        codewords[i] = b;
    }
    int used_bytes = (bit_pos + 7) / 8;
    for (int i = used_bytes; i < 80; i++) {
        codewords[i] = ((i - used_bytes) % 2 == 0) ? 0xEC : 0x11;
    }

    uint8_t gen[21] = {1};
    uint8_t root = 1;
    for (int i = 0; i < 20; i++) {
        for (int j = i + 1; j > 0; j--) {
            gen[j] = gen[j - 1] ^ gf_mul(gen[j], root);
        }
        gen[0] = gf_mul(gen[0], root);
        root = gf_mul(root, 0x02);
    }

    uint8_t rem[20];
    memset(rem, 0, sizeof(rem));
    for (int i = 0; i < 80; i++) {
        uint8_t factor = codewords[i] ^ rem[0];
        memmove(rem, rem + 1, 19);
        rem[19] = 0;
        for (int j = 0; j < 20; j++) {
            rem[j] ^= gf_mul(gen[19 - j], factor);
        }
    }
    memcpy(codewords + 80, rem, 20);

    int total_bits = 100 * 8;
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
    generate_qr_v4(url);

    int border = 4;
    int total_modules = QR_SIZE + (border * 2);
    int scale = 5;

    int qr_px = total_modules * scale;
    int start_x = (SCREEN_WIDTH - qr_px) / 2;
    int start_y = 36 + ((SCREEN_HEIGHT - 36 - qr_px) / 2);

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

// ============================================================================
// PSP SYSTEM CALLBACKS & WI-FI CONNECTION
// ============================================================================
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

int connect_wifi_direct(void) {
    sceUtilityLoadModule(PSP_MODULE_NET_COMMON);
    sceUtilityLoadModule(PSP_MODULE_NET_INET);

    if (sceNetInit(128 * 1024, 42, 4 * 1024, 42, 4 * 1024) < 0) return -1;
    if (sceNetInetInit() < 0) return -2;
    if (sceNetApctlInit(0x8000, 48) < 0) return -3;
    sceNetResolverInit();

    if (sceNetApctlConnect(1) < 0) return -4;

    int state = 0;
    int timeout = 0;
    while (g_running) {
        sceNetApctlGetState(&state);
        if (state == PSP_NET_APCTL_STATE_GOT_IP) return 0;
        sceDisplayWaitVblankStart();
        if (++timeout > 900) return -5;
    }
    return -6;
}

// ============================================================================
// NATIVE PSP DNS RESOLVER + MBEDTLS SOCKET TRANSPORT
// ============================================================================
static uint8_t resolver_buf[1024];

int psp_resolve_host(const char *hostname, struct in_addr *out_addr) {
    int rid = -1;
    if (sceNetResolverCreate(&rid, resolver_buf, sizeof(resolver_buf)) == 0) {
        int res = sceNetResolverStartNtoA(rid, hostname, out_addr, 2, 3);
        sceNetResolverDelete(rid);
        if (res == 0) return 0;
    }
    struct hostent *he = gethostbyname(hostname);
    if (he && he->h_addr_list && he->h_addr_list[0]) {
        memcpy(out_addr, he->h_addr_list[0], sizeof(struct in_addr));
        return 0;
    }
    return -1;
}

typedef struct {
    int fd;
    int active;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;
} TlsClient;

static TlsClient g_tls;

static int psp_net_send(void *ctx, const unsigned char *buf, size_t len) {
    int fd = *(int *)ctx;
    if (fd < 0) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    int ret = sceNetInetSend(fd, buf, len, 0);
    if (ret < 0) return MBEDTLS_ERR_SSL_WANT_WRITE;
    return ret;
}

static int psp_net_recv(void *ctx, unsigned char *buf, size_t len) {
    int fd = *(int *)ctx;
    if (fd < 0) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    int ret = sceNetInetRecv(fd, buf, len, 0);
    if (ret < 0) return MBEDTLS_ERR_SSL_WANT_READ;
    return ret;
}

void tls_close(TlsClient *tc) {
    if (!tc || !tc->active) return;
    mbedtls_ssl_close_notify(&tc->ssl);
    if (tc->fd >= 0) sceNetInetClose(tc->fd);
    mbedtls_ssl_free(&tc->ssl);
    mbedtls_ssl_config_free(&tc->conf);
    mbedtls_ctr_drbg_free(&tc->ctr_drbg);
    mbedtls_entropy_free(&tc->entropy);
    tc->fd = -1;
    tc->active = 0;
}

int tls_connect(TlsClient *tc, const char *host, int port) {
    tls_close(tc);
    memset(tc, 0, sizeof(TlsClient));
    tc->fd = -1;

    struct in_addr ip;
    memset(&ip, 0, sizeof(ip));
    if (psp_resolve_host(host, &ip) < 0) return -1;

    tc->fd = sceNetInetSocket(AF_INET, SOCK_STREAM, 0);
    if (tc->fd < 0) return -2;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_len = sizeof(addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr = ip;

    if (sceNetInetConnect(tc->fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        int err = sceNetInetGetErrno();
        pspDebugScreenPrintf("TCP err: %d (IP: %s)\n", err, inet_ntoa(ip));
        sceNetInetClose(tc->fd);
        tc->fd = -1;
        return -3;
    }

    mbedtls_ssl_init(&tc->ssl);
    mbedtls_ssl_config_init(&tc->conf);
    mbedtls_entropy_init(&tc->entropy);
    mbedtls_ctr_drbg_init(&tc->ctr_drbg);
    tc->active = 1;

    u64 tick = 0;
    sceRtcGetCurrentTick(&tick);
    if (mbedtls_ctr_drbg_seed(&tc->ctr_drbg, mbedtls_entropy_func, &tc->entropy,
                              (const unsigned char *)&tick, sizeof(tick)) != 0) {
        tls_close(tc);
        return -4;
    }

    if (mbedtls_ssl_config_defaults(&tc->conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        tls_close(tc);
        return -5;
    }

    mbedtls_ssl_conf_authmode(&tc->conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&tc->conf, mbedtls_ctr_drbg_random, &tc->ctr_drbg);

    if (mbedtls_ssl_setup(&tc->ssl, &tc->conf) != 0) {
        tls_close(tc);
        return -6;
    }

    mbedtls_ssl_set_hostname(&tc->ssl, host);
    mbedtls_ssl_set_bio(&tc->ssl, &tc->fd, psp_net_send, psp_net_recv, NULL);

    int ret;
    while ((ret = mbedtls_ssl_handshake(&tc->ssl)) != 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            tls_close(tc);
            return -7;
        }
    }
    return 0;
}

// ============================================================================
// WEBSOCKET FRAMING OVER TLS FOR DISCORD REMOTE AUTH V2
// ============================================================================
static uint8_t ws_frame_buf[2560];

int ws_send_text(TlsClient *tc, const char *msg) {
    if (!tc || !tc->active || !msg) return -1;
    size_t len = strlen(msg);
    if (len > 2400) return -1;

    size_t hlen = 0;
    uint8_t mask[4] = {0x12, 0x34, 0x56, 0x78};

    ws_frame_buf[0] = 0x81;
    if (len <= 125) {
        ws_frame_buf[1] = 0x80 | (uint8_t)len;
        hlen = 2;
    } else {
        ws_frame_buf[1] = 0x80 | 126;
        ws_frame_buf[2] = (len >> 8) & 0xFF;
        ws_frame_buf[3] = len & 0xFF;
        hlen = 4;
    }
    memcpy(ws_frame_buf + hlen, mask, 4);
    hlen += 4;

    for (size_t i = 0; i < len; i++) {
        ws_frame_buf[hlen + i] = ((uint8_t)msg[i]) ^ mask[i & 3];
    }

    size_t total = hlen + len;
    size_t sent = 0;
    while (sent < total) {
        int r = mbedtls_ssl_write(&tc->ssl, ws_frame_buf + sent, total - sent);
        if (r <= 0) return -1;
        sent += r;
    }
    return 0;
}

int ws_recv_text(TlsClient *tc, char *out, size_t max_out) {
    if (!tc || !tc->active || !out || max_out < 2) return -1;
    uint8_t hdr[2];
    int r = mbedtls_ssl_read(&tc->ssl, hdr, 2);
    if (r <= 0) return -1;

    uint8_t opcode = hdr[0] & 0x0F;
    size_t len = hdr[1] & 0x7F;
    if (len == 126) {
        uint8_t ext[2];
        if (mbedtls_ssl_read(&tc->ssl, ext, 2) <= 0) return -1;
        len = ((size_t)ext[0] << 8) | ext[1];
    } else if (len == 127) {
        return -1;
    }

    if (len >= max_out) len = max_out - 1;
    size_t got = 0;
    while (got < len) {
        int n = mbedtls_ssl_read(&tc->ssl, (unsigned char *)out + got, len - got);
        if (n <= 0) return -1;
        got += n;
    }
    out[got] = '\0';
    if (opcode == 8) return -2;
    return (int)got;
}

// ============================================================================
// DISCORD REMOTE AUTH QR LOGIN FLOW (PROPER HEADERS -> 101 SWITCHING PROTOCOLS)
// ============================================================================
static mbedtls_pk_context g_pk;
static mbedtls_entropy_context g_pk_entropy;
static mbedtls_ctr_drbg_context g_pk_drbg;
static unsigned char g_der_buf[1024];
static unsigned char g_pub_b64[1024];
static unsigned char g_kbuf[2048];
static char g_ws_msg[2048];
static char g_ws_out[2048];

static void base64_to_base64url(char *str) {
    size_t w = 0;
    for (size_t r = 0; str[r]; r++) {
        if (str[r] == '+') str[w++] = '-';
        else if (str[r] == '/') str[w++] = '_';
        else if (str[r] == '=') continue;
        else str[w++] = str[r];
    }
    str[w] = '\0';
}

static void extract_json_str(const char *json, const char *key, char *out, size_t max) {
    if (!json || !key || !out || max == 0) return;
    out[0] = '\0';
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return;
    p += strlen(pat);
    while (*p == ' ' || *p == ':' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') return;
    p++;
    const char *e = strchr(p, '"');
    if (!e) return;
    size_t len = (size_t)(e - p);
    if (len >= max) len = max - 1;
    memcpy(out, p, len);
    out[len] = '\0';
}

int discord_qr_login(char *token_out, size_t token_max) {
    mbedtls_pk_init(&g_pk);
    mbedtls_entropy_init(&g_pk_entropy);
    mbedtls_ctr_drbg_init(&g_pk_drbg);

    u64 tick = 0;
    sceRtcGetCurrentTick(&tick);
    if (mbedtls_ctr_drbg_seed(&g_pk_drbg, mbedtls_entropy_func, &g_pk_entropy,
                              (const unsigned char *)&tick, sizeof(tick)) != 0) {
        pspDebugScreenPrintf("Err: RNG seed failed\n");
        goto fail_pk;
    }

    if (mbedtls_pk_setup(&g_pk, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA)) != 0) {
        pspDebugScreenPrintf("Err: PK setup failed\n");
        goto fail_pk;
    }
    mbedtls_rsa_set_padding(mbedtls_pk_rsa(g_pk), MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA256);

    int loaded = 0;
    FILE *kf = fopen("rsa_key.der", "rb");
    if (kf) {
        size_t klen = fread(g_kbuf, 1, sizeof(g_kbuf), kf);
        fclose(kf);
        if (klen > 0 && mbedtls_pk_parse_key(&g_pk, g_kbuf, klen, NULL, 0) == 0) {
            loaded = 1;
        }
    }

    if (!loaded) {
        pspDebugScreenPrintf("Generating QR security key (first boot only)...\n");
        sceDisplayWaitVblankStart();
        if (mbedtls_rsa_gen_key(mbedtls_pk_rsa(g_pk), mbedtls_ctr_drbg_random, &g_pk_drbg, 2048, 65537) != 0) {
            pspDebugScreenPrintf("Err: RSA keygen failed\n");
            goto fail_pk;
        }
        int klen = mbedtls_pk_write_key_der(&g_pk, g_kbuf, sizeof(g_kbuf));
        if (klen > 0) {
            FILE *wf = fopen("rsa_key.der", "wb");
            if (wf) {
                fwrite(g_kbuf + sizeof(g_kbuf) - klen, 1, klen, wf);
                fclose(wf);
            }
        }
    }

    int der_len = mbedtls_pk_write_pubkey_der(&g_pk, g_der_buf, sizeof(g_der_buf));
    if (der_len <= 0) {
        pspDebugScreenPrintf("Err: Pubkey DER failed\n");
        goto fail_pk;
    }
    unsigned char *der_start = g_der_buf + sizeof(g_der_buf) - der_len;

    size_t pub_b64_len = 0;
    if (mbedtls_base64_encode(g_pub_b64, sizeof(g_pub_b64), &pub_b64_len, der_start, der_len) != 0) {
        pspDebugScreenPrintf("Err: Base64 failed\n");
        goto fail_pk;
    }
    g_pub_b64[pub_b64_len] = '\0';

    pspDebugScreenPrintf("Connecting to Discord Remote Auth...\n");
    sceDisplayWaitVblankStart();

    int tls_err = tls_connect(&g_tls, "remote-auth-gateway.discord.gg", 443);
    if (tls_err < 0) {
        pspDebugScreenPrintf("Err: TLS connect failed (%d)\n", tls_err);
        goto fail_pk;
    }

    // Properly separated headers with \r\n and standard browser User-Agent so Cloudflare allows upgrade
    char ws_req[640];
    snprintf(ws_req, sizeof(ws_req),
        "GET /?v=2 HTTP/1.1\r\n"
        "Host: remote-auth-gateway.discord.gg\r\n"
        "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36\r\n"
        "Origin: https://discord.com"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n");
    mbedtls_ssl_write(&g_tls.ssl, (const unsigned char *)ws_req, strlen(ws_req));

    char http_hdr[1024];
    int hn = mbedtls_ssl_read(&g_tls.ssl, (unsigned char *)http_hdr, sizeof(http_hdr) - 1);
    if (hn <= 0) {
        pspDebugScreenPrintf("Err: WS handshake empty read\n");
        tls_close(&g_tls);
        goto fail_pk;
    }
    http_hdr[hn] = '\0';
    if (!strstr(http_hdr, "101")) {
        http_hdr[80] = '\0';
        pspDebugScreenPrintf("Err: WS rejected: %s\n", http_hdr);
        tls_close(&g_tls);
        goto fail_pk;
    }

    int success = 0;
    SceCtrlData pad;

    while (g_running) {
        sceCtrlPeekBufferPositive(&pad, 1);
        if (pad.Buttons & PSP_CTRL_START) break;

        int n = ws_recv_text(&g_tls, g_ws_msg, sizeof(g_ws_msg));
        if (n <= 0) {
            pspDebugScreenPrintf("Err: WS closed (%d)\n", n);
            break;
        }

        char op[32];
        extract_json_str(g_ws_msg, "op", op, sizeof(op));

        if (strcmp(op, "hello") == 0) {
            pspDebugScreenPrintf("Gateway hello -> sending public key...\n");
            sceDisplayWaitVblankStart();
            snprintf(g_ws_out, sizeof(g_ws_out), "{\"op\":\"init\",\"encoded_public_key\":\"%s\"}", g_pub_b64);
            ws_send_text(&g_tls, g_ws_out);
        } else if (strcmp(op, "nonce_proof") == 0) {
            pspDebugScreenPrintf("Gateway nonce_proof -> decrypting...\n");
            sceDisplayWaitVblankStart();
            char enc_nonce[512];
            extract_json_str(g_ws_msg, "encrypted_nonce", enc_nonce, sizeof(enc_nonce));
            if (enc_nonce[0] == '\0') {
                pspDebugScreenPrintf("Err: empty encrypted_nonce\n");
                break;
            }

            unsigned char cipher[256];
            size_t cipher_len = 0;
            if (mbedtls_base64_decode(cipher, sizeof(cipher), &cipher_len,
                                      (unsigned char *)enc_nonce, strlen(enc_nonce)) != 0) {
                pspDebugScreenPrintf("Err: nonce base64 decode failed\n");
                break;
            }

            unsigned char plain[64];
            size_t plain_len = 0;
            int dec_ret = mbedtls_rsa_rsaes_oaep_decrypt(
                    mbedtls_pk_rsa(g_pk), mbedtls_ctr_drbg_random, &g_pk_drbg,
                    MBEDTLS_RSA_PRIVATE, NULL, 0, &plain_len, cipher, plain, sizeof(plain));
            if (dec_ret != 0) {
                pspDebugScreenPrintf("Err: RSA OAEP decrypt failed (%d)\n", dec_ret);
                break;
            }

            unsigned char hash[32];
            mbedtls_sha256(plain, plain_len, hash, 0);

            char proof_b64[64];
            size_t proof_len = 0;
            mbedtls_base64_encode((unsigned char *)proof_b64, sizeof(proof_b64), &proof_len, hash, 32);
            proof_b64[proof_len] = '\0';
            base64_to_base64url(proof_b64);

            snprintf(g_ws_out, sizeof(g_ws_out), "{\"op\":\"nonce_proof\",\"proof\":\"%s\"}", proof_b64);
            ws_send_text(&g_tls, g_ws_out);
        } else if (strcmp(op, "pending_remote_init") == 0) {
            char fp[128];
            extract_json_str(g_ws_msg, "fingerprint", fp, sizeof(fp));
            if (fp[0] == '\0') {
                pspDebugScreenPrintf("Err: empty fingerprint\n");
                break;
            }

            char ra_url[192];
            snprintf(ra_url, sizeof(ra_url), "https://discord.com", fp);

            pspDebugScreenClear();
            pspDebugScreenPrintf("Open Discord App -> Scan QR (START to exit):\n");
            render_qr_code(ra_url);
            sceDisplayWaitVblankStart();
        } else if (strcmp(op, "pending_ticket") == 0) {
            pspDebugScreenSetXY(0, 1);
            pspDebugScreenPrintf("Scanned! Tap 'Log In' on your phone...        \n");
            sceDisplayWaitVblankStart();
        } else if (strcmp(op, "finish") == 0) {
            char enc_tok[1024];
            extract_json_str(g_ws_msg, "encrypted_token", enc_tok, sizeof(enc_tok));
            if (enc_tok[0] == '\0') break;

            unsigned char cipher[256];
            size_t cipher_len = 0;
            if (mbedtls_base64_decode(cipher, sizeof(cipher), &cipher_len,
                                      (unsigned char *)enc_tok, strlen(enc_tok)) != 0) break;

            size_t tok_len = 0;
            if (mbedtls_rsa_rsaes_oaep_decrypt(
                    mbedtls_pk_rsa(g_pk), mbedtls_ctr_drbg_random, &g_pk_drbg,
                    MBEDTLS_RSA_PRIVATE, NULL, 0, &tok_len, cipher,
                    (unsigned char *)token_out, token_max - 1) == 0) {
                token_out[tok_len] = '\0';
                success = 1;
            }
            break;
        } else {
            g_ws_msg[70] = '\0';
            pspDebugScreenPrintf("Err: unknown msg: %s\n", g_ws_msg);
            break;
        }
    }

    tls_close(&g_tls);
    mbedtls_pk_free(&g_pk);
    mbedtls_ctr_drbg_free(&g_pk_drbg);
    mbedtls_entropy_free(&g_pk_entropy);
    return success ? 0 : -1;

fail_pk:
    mbedtls_pk_free(&g_pk);
    mbedtls_ctr_drbg_free(&g_pk_drbg);
    mbedtls_entropy_free(&g_pk_entropy);
    return -1;
}

// ============================================================================
// DISCORD REST API CHAT CLIENT
// ============================================================================
static char api_buf[32768];
static char http_req_buf[2048];

int discord_https_req(const char *method, const char *path, const char *token, const char *body, char *resp_out, size_t resp_max) {
    if (tls_connect(&g_tls, "discord.com", 443) < 0) return -1;

    int body_len = body ? (int)strlen(body) : 0;
    if (body && body_len > 0) {
        snprintf(http_req_buf, sizeof(http_req_buf),
            "%s %s HTTP/1.1\r\n"
            "Host: discord.com\r\n"
            "Authorization: %s\r\n"
            "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36\r\n"
            "Content-Type: application/json\r\n"
            "Content-Length: %d\r\n"
            "Connection: close\r\n\r\n%s",
            method, path, token, body_len, body);
    } else {
        snprintf(http_req_buf, sizeof(http_req_buf),
            "%s %s HTTP/1.1\r\n"
            "Host: discord.com\r\n"
            "Authorization: %s\r\n"
            "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36\r\n"
            "Connection: close\r\n\r\n",
            method, path, token);
    }

    mbedtls_ssl_write(&g_tls.ssl, (const unsigned char *)http_req_buf, strlen(http_req_buf));

    size_t total = 0;
    while (total < resp_max - 1) {
        int r = mbedtls_ssl_read(&g_tls.ssl, (unsigned char *)resp_out + total, resp_max - 1 - total);
        if (r <= 0) break;
        total += r;
    }
    resp_out[total] = '\0';
    tls_close(&g_tls);
    return (int)total;
}

int open_psp_osk(char *out_text, size_t max_len) {
    sceGuInit();
    sceGuStart(GU_DIRECT, gu_list);
    sceGuDrawBuffer(GU_PSM_8888, (void *)0, BUF_WIDTH);
    sceGuDispBuffer(SCREEN_WIDTH, SCREEN_HEIGHT, (void *)0x88000, BUF_WIDTH);
    sceGuFinish();
    sceGuSync(0, 0);
    sceGuDisplay(GU_TRUE);

    unsigned short intext[128] = {0};
    unsigned short outtext[128] = {0};
    unsigned short desc[32] = {'E','n','t','e','r',' ','M','e','s','s','a','g','e',0};

    SceUtilityOskData data;
    memset(&data, 0, sizeof(data));
    data.language = PSP_UTILITY_OSK_LANGUAGE_DEFAULT;
    data.lines = 1;
    data.unk_24 = 1;
    data.inputtype = PSP_UTILITY_OSK_INPUTTYPE_ALL;
    data.desc = desc;
    data.intext = intext;
    data.outtextlength = 127;
    data.outtextlimit = 127;
    data.outtext = outtext;

    SceUtilityOskParams params;
    memset(&params, 0, sizeof(params));
    params.base.size = sizeof(params);
    params.base.language = PSP_SYSTEMPARAM_LANGUAGE_ENGLISH;
    params.base.buttonSwap = PSP_UTILITY_ACCEPT_CROSS;
    params.base.graphicsThread = 17;
    params.base.accessThread = 19;
    params.base.fontThread = 18;
    params.base.soundThread = 16;
    params.datacount = 1;
    params.data = &data;

    sceUtilityOskInitStart(&params);

    int done = 0;
    while (!done && g_running) {
        sceGuStart(GU_DIRECT, gu_list);
        sceGuClearColor(0xFF000000);
        sceGuClear(GU_COLOR_BUFFER_BIT);
        sceGuFinish();
        sceGuSync(0, 0);

        switch (sceUtilityOskGetStatus()) {
            case PSP_UTILITY_DIALOG_VISIBLE:
                sceUtilityOskUpdate(1);
                break;
            case PSP_UTILITY_DIALOG_QUIT:
                sceUtilityOskShutdownStart();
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

    sceGuTerm();
    sceDisplaySetMode(0, SCREEN_WIDTH, SCREEN_HEIGHT);
    sceDisplaySetFrameBuf((void *)0x44000000, BUF_WIDTH, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_IMMEDIATE);

    size_t i = 0;
    while (outtext[i] && i < max_len - 1) {
        char ch = (char)(outtext[i] & 0x7F);
        if (ch == '"' || ch == '\\') ch = '\'';
        out_text[i] = ch;
        i++;
    }
    out_text[i] = '\0';
    return (int)i;
}

void parse_and_show_messages(const char *raw_http, const char *channel_name) {
    pspDebugScreenClear();
    pspDebugScreenPrintf("=== PSP Discord #%s ===\n", channel_name);
    pspDebugScreenPrintf("[SQUARE] Send Msg | [TRIANGLE] Refresh | [START] Exit\n");
    pspDebugScreenPrintf("------------------------------------------------------------\n");

    const char *body = strstr(raw_http, "\r\n\r\n");
    if (!body) {
        pspDebugScreenPrintf("Failed to load messages.\n");
        return;
    }
    body += 4;

    const char *cursor = body;
    int shown = 0;
    while (shown < 12) {
        const char *c_key = strstr(cursor, "\"content\"");
        if (!c_key) break;
        char content[128];
        extract_json_str(c_key, "content", content, sizeof(content));

        char author[32] = "User";
        const char *u_key = strstr(c_key, "\"username\"");
        if (u_key) {
            extract_json_str(u_key, "username", author, sizeof(author));
        }

        if (content[0] != '\0') {
            pspDebugScreenPrintf("<%s> %s\n", author, content);
            shown++;
        }
        cursor = c_key + 9;
    }
}

int main(void) {
    SetupCallbacks();
    sceDisplaySetMode(0, SCREEN_WIDTH, SCREEN_HEIGHT);
    sceDisplaySetFrameBuf((void *)0x44000000, BUF_WIDTH, PSP_DISPLAY_PIXEL_FORMAT_8888, PSP_DISPLAY_SETBUF_IMMEDIATE);

    pspDebugScreenInit();
    pspDebugScreenSetBackColor(0xFF000000);
    pspDebugScreenSetTextColor(0xFFFFFFFF);

    pspDebugScreenPrintf("Connecting PSP Wi-Fi...\n");
    sceDisplayWaitVblankStart();

    int wifi_err = connect_wifi_direct();
    if (wifi_err < 0) {
        pspDebugScreenPrintf("Wi-Fi failed (code %d)!\n", wifi_err);
        sceKernelDelayThread(3 * 1000 * 1000);
        sceKernelExitGame();
        return 0;
    }

    char token[256] = {0};
    FILE *f = fopen("token.txt", "r");
    if (f) {
        if (fgets(token, sizeof(token), f)) {
            char *nl = strpbrk(token, "\r\n");
            if (nl) *nl = '\0';
        }
        fclose(f);
    }

    if (token[0] == '\0') {
        if (discord_qr_login(token, sizeof(token)) < 0 || token[0] == '\0') {
            pspDebugScreenPrintf("QR Login failed. Press START to exit.\n");
            while (g_running) {
                SceCtrlData pad;
                sceCtrlPeekBufferPositive(&pad, 1);
                if (pad.Buttons & PSP_CTRL_START) break;
                sceDisplayWaitVblankStart();
            }
            if (g_running) sceKernelExitGame();
            else sceKernelSleepThread();
            return 0;
        }
        f = fopen("token.txt", "w");
        if (f) {
            fprintf(f, "%s", token);
            fclose(f);
        }
    }

    pspDebugScreenClear();
    pspDebugScreenPrintf("Loading Discord servers & channels...\n");
    sceDisplayWaitVblankStart();

    char guild_id[32] = {0};
    char channel_id[32] = {0};
    char channel_name[32] = "general";

    if (discord_https_req("GET", "/api/v9/users/@me/guilds", token, NULL, api_buf, sizeof(api_buf)) > 0) {
        const char *body = strstr(api_buf, "\r\n\r\n");
        if (body) extract_json_str(body + 4, "id", guild_id, sizeof(guild_id));
    }

    if (guild_id[0] != '\0') {
        char ch_path[96];
        snprintf(ch_path, sizeof(ch_path), "/api/v9/guilds/%s/channels", guild_id);
        if (discord_https_req("GET", ch_path, token, NULL, api_buf, sizeof(api_buf)) > 0) {
            const char *body = strstr(api_buf, "\r\n\r\n");
            if (body) {
                const char *t0 = strstr(body + 4, "\"type\":0");
                if (!t0) t0 = strstr(body + 4, "\"type\": 0");
                if (t0) {
                    const char *search_start = (t0 - 150 > body + 4) ? (t0 - 150) : (body + 4);
                    extract_json_str(search_start, "id", channel_id, sizeof(channel_id));
                    extract_json_str(search_start, "name", channel_name, sizeof(channel_name));
                }
            }
        }
    }

    if (channel_id[0] == '\0') {
        pspDebugScreenPrintf("No text channel found! Press START to exit.\n");
        while (g_running) {
            SceCtrlData pad;
            sceCtrlPeekBufferPositive(&pad, 1);
            if (pad.Buttons & PSP_CTRL_START) break;
            sceDisplayWaitVblankStart();
        }
        if (g_running) sceKernelExitGame();
        else sceKernelSleepThread();
        return 0;
    }

    char msg_path[96];
    snprintf(msg_path, sizeof(msg_path), "/api/v9/channels/%s/messages?limit=12", channel_id);

    discord_https_req("GET", msg_path, token, NULL, api_buf, sizeof(api_buf));
    parse_and_show_messages(api_buf, channel_name);

    SceCtrlData pad, old_pad;
    memset(&old_pad, 0, sizeof(old_pad));

    while (g_running) {
        sceCtrlPeekBufferPositive(&pad, 1);
        unsigned int pressed = pad.Buttons & ~old_pad.Buttons;
        old_pad = pad;

        if (pressed & PSP_CTRL_START) {
            break;
        } else if (pressed & PSP_CTRL_TRIANGLE) {
            pspDebugScreenSetXY(0, 1);
            pspDebugScreenPrintf("Refreshing messages...                                      \n");
            discord_https_req("GET", msg_path, token, NULL, api_buf, sizeof(api_buf));
            parse_and_show_messages(api_buf, channel_name);
        } else if (pressed & PSP_CTRL_SQUARE) {
            char msg_text[128] = {0};
            if (open_psp_osk(msg_text, sizeof(msg_text)) > 0 && msg_text[0] != '\0') {
                char post_path[96];
                char json_body[256];
                snprintf(post_path, sizeof(post_path), "/api/v9/channels/%s/messages", channel_id);
                snprintf(json_body, sizeof(json_body), "{\"content\":\"%s\"}", msg_text);
                discord_https_req("POST", post_path, token, json_body, api_buf, sizeof(api_buf));

                discord_https_req("GET", msg_path, token, NULL, api_buf, sizeof(api_buf));
                parse_and_show_messages(api_buf, channel_name);
            } else {
                parse_and_show_messages(api_buf, channel_name);
            }
        }

        sceDisplayWaitVblankStart();
    }

    if (g_running) sceKernelExitGame();
    else sceKernelSleepThread();
    return 0;
}
