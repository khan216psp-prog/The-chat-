#include <pspkernel.h>
#include <pspdebug.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <pspnet.h>
#include <pspnet_inet.h>
#include <pspnet_apctl.h>
#include <pspnet_resolver.h>
#include <psputility.h>
#include <psprtc.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#include "mbedtls/version.h"
#include "mbedtls/ssl.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/pk.h"
#include "mbedtls/rsa.h"
#include "mbedtls/base64.h"
#include "mbedtls/sha256.h"

PSP_MODULE_INFO("pspClient", 0, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);

#define printf pspDebugScreenPrintf

static int exit_request = 0;
static char discord_token[256] = {0};

struct psp_sockaddr_in {
    uint8_t sin_len;
    uint8_t sin_family;
    uint16_t sin_port;
    uint32_t sin_addr;
    char sin_zero[8];
};

static uint16_t psp_htons(uint16_t v) { return (uint16_t)((v << 8) | (v >> 8)); }

int exit_callback(int a, int b, void *c) { (void)a; (void)b; (void)c; exit_request = 1; return 0; }
int callback_thread(SceSize args, void *argp) {
    (void)args; (void)argp;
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
 * QR Code Generator (Version 5, 37x37 modules, ECC-L, up to 106 chars)
 * ========================================================================= */
#define QR_SIZE 37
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
            qr_set_func(cx + dx, cy + dy, (abs(dx) == 2 || abs(dy) == 2 || (dx == 0 && dy == 0)) ? 1 : 0);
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
    qr_align(30, 30);

    for (int i = 8; i < QR_SIZE - 8; i++) {
        qr_set_func(i, 6, (i % 2) == 0);
        qr_set_func(6, i, (i % 2) == 0);
    }
    qr_set_func(8, QR_SIZE - 8, 1);

    for (int i = 0; i < 9; i++) {
        if (!qr_func[8][i]) qr_func[8][i] = 1;
        if (!qr_func[i][8]) qr_func[i][8] = 1;
    }
    for (int i = 0; i < 8; i++) {
        qr_func[8][QR_SIZE - 1 - i] = 1;
        qr_func[QR_SIZE - 1 - i][8] = 1;
    }

    uint8_t cw[134];
    memset(cw, 0, sizeof(cw));
    int len = (int)strlen(text);
    if (len > 106) len = 106;

    int bit_idx = 0;
    #define PUT_BITS(val, nbits) do { \
        for (int b = (nbits) - 1; b >= 0; b--) { \
            if (((val) >> b) & 1) cw[bit_idx >> 3] |= (uint8_t)(1 << (7 - (bit_idx & 7))); \
            bit_idx++; \
        } \
    } while (0)

    PUT_BITS(0x4, 4);
    PUT_BITS(len, 8);
    for (int i = 0; i < len; i++) PUT_BITS((uint8_t)text[i], 8);
    PUT_BITS(0x0, 4);
    #undef PUT_BITS

    int byte_pos = (bit_idx + 7) >> 3;
    uint8_t pad_bytes[2] = {0xEC, 0x11};
    for (int i = byte_pos; i < 108; i++) cw[i] = pad_bytes[(i - byte_pos) & 1];

    uint8_t gen[27] = {1};
    uint8_t root = 1;
    for (int i = 0; i < 26; i++) {
        for (int j = i + 1; j > 0; j--) gen[j] = (uint8_t)(gen[j] ^ gf_mul(gen[j - 1], root));
        root = gf_mul(root, 2);
    }

    uint8_t rem[26];
    memset(rem, 0, sizeof(rem));
    for (int i = 0; i < 108; i++) {
        uint8_t factor = (uint8_t)(cw[i] ^ rem[0]);
        memmove(rem, rem + 1, 25);
        rem[25] = 0;
        for (int j = 0; j < 26; j++) rem[j] ^= gf_mul(gen[j + 1], factor);
    }
    memcpy(cw + 108, rem, 26);

    int total_bits = 134 * 8;
    int b_ptr = 0, up = 1;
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

static void draw_qr_clean(void) {
    int ox = 15;
    for (int y = -1; y <= QR_SIZE; y++) {
        pspDebugScreenSetXY(ox, y + 2);
        for (int x = -1; x <= QR_SIZE; x++) {
            int black = (x >= 0 && x < QR_SIZE && y >= 0 && y < QR_SIZE) ? qr_grid[y][x] : 0;
            pspDebugScreenSetBackColor(black ? 0xFF000000 : 0xFFFFFFFF);
            printf(" ");
        }
    }
    pspDebugScreenSetBackColor(0xFF000000);
    pspDebugScreenSetTextColor(0xFFFFFFFF);
    pspDebugScreenSetXY(0, 0);
}

/* =========================================================================
 * PSP Networking + mbedTLS Transport
 * ========================================================================= */
static int psp_entropy_source(void *data, unsigned char *output, size_t len, size_t *olen) {
    (void)data;
    u64 tick;
    sceRtcGetCurrentTick(&tick);
    for (size_t i = 0; i < len; i++) {
        tick = tick * 6364136223846793005ULL + 1442695040888963407ULL;
        output[i] = (unsigned char)(tick >> 32);
    }
    *olen = len;
    return 0;
}

static int tls_net_send(void *ctx, const unsigned char *buf, size_t len) {
    int sock = *(int *)ctx;
    int r = sceNetInetSend(sock, buf, len, 0);
    return (r < 0) ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : r;
}

static int tls_net_recv(void *ctx, unsigned char *buf, size_t len) {
    int sock = *(int *)ctx;
    int r = sceNetInetRecv(sock, buf, len, 0);
    return (r < 0) ? MBEDTLS_ERR_SSL_INTERNAL_ERROR : r;
}

static int connect_host_tls(const char *host, int port, int *out_sock, mbedtls_ssl_context *ssl, mbedtls_ssl_config *conf, mbedtls_ctr_drbg_context *ctr) {
    int rid = -1;
    char buf[1024];
    uint32_t ip = 0;

    if (sceNetResolverCreate(&rid, buf, sizeof(buf)) < 0) return -1;
    int res = sceNetResolverStartNtoA(rid, host, &ip, 2, 3);
    sceNetResolverDelete(rid);
    if (res < 0) return -2;

    int sock = sceNetInetSocket(2, 1, 0);
    if (sock < 0) return -3;

    struct psp_sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_len = sizeof(addr);
    addr.sin_family = 2;
    addr.sin_port = psp_htons((uint16_t)port);
    addr.sin_addr = ip;

    if (sceNetInetConnect(sock, (void *)&addr, sizeof(addr)) < 0) {
        sceNetInetClose(sock);
        return -4;
    }

    *out_sock = sock;
    mbedtls_ssl_init(ssl);
    mbedtls_ssl_config_init(conf);
    mbedtls_ssl_config_defaults(conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    mbedtls_ssl_conf_authmode(conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(conf, mbedtls_ctr_drbg_random, ctr);
    mbedtls_ssl_setup(ssl, conf);
    mbedtls_ssl_set_hostname(ssl, host);
    mbedtls_ssl_set_bio(ssl, out_sock, tls_net_send, tls_net_recv, NULL);

    int ret;
    while ((ret = mbedtls_ssl_handshake(ssl)) != 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            return -5;
        }
    }
    return 0;
}

static void ws_send_text(mbedtls_ssl_context *ssl, const char *json) {
    size_t len = strlen(json);
    uint8_t hdr[14];
    size_t hlen = 0;
    hdr[0] = 0x81;
    if (len < 126) {
        hdr[1] = (uint8_t)(0x80 | len);
        hlen = 2;
    } else {
        hdr[1] = 0x80 | 126;
        hdr[2] = (uint8_t)((len >> 8) & 0xFF);
        hdr[3] = (uint8_t)(len & 0xFF);
        hlen = 4;
    }
    uint8_t mask[4] = {0x12, 0x34, 0x56, 0x78};
    memcpy(hdr + hlen, mask, 4);
    hlen += 4;

    uint8_t *frame = (uint8_t *)malloc(hlen + len);
    if (!frame) return;
    memcpy(frame, hdr, hlen);
    for (size_t i = 0; i < len; i++) frame[hlen + i] = (uint8_t)json[i] ^ mask[i & 3];
    mbedtls_ssl_write(ssl, frame, hlen + len);
    free(frame);
}

static int ws_recv_text(mbedtls_ssl_context *ssl, char *out, int max_len) {
    uint8_t hdr[2];
    if (mbedtls_ssl_read(ssl, hdr, 2) <= 0) return -1;
    uint64_t plen = hdr[1] & 0x7F;
    if (plen == 126) {
        uint8_t ext[2];
        if (mbedtls_ssl_read(ssl, ext, 2) <= 0) return -1;
        plen = (uint64_t)((ext[0] << 8) | ext[1]);
    }
    int to_read = (plen < (uint64_t)(max_len - 1)) ? (int)plen : (max_len - 1);
    int got = 0;
    while (got < to_read) {
        int r = mbedtls_ssl_read(ssl, (unsigned char *)out + got, (size_t)(to_read - got));
        if (r <= 0) break;
        got += r;
    }
    out[got] = '\0';
    return got;
}

static int extract_json_str(const char *json, const char *key, char *out, int out_sz) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(json, pat);
    if (!p) return 0;
    p += strlen(pat);
    const char *e = strchr(p, '"');
    if (!e) return 0;
    int n = (int)(e - p);
    if (n >= out_sz) n = out_sz - 1;
    memcpy(out, p, (size_t)n);
    out[n] = '\0';
    return 1;
}

static int rsa_oaep_decrypt_compat(mbedtls_rsa_context *rsa, mbedtls_ctr_drbg_context *ctr, const unsigned char *in, unsigned char *out, size_t out_max, size_t *olen) {
#if MBEDTLS_VERSION_MAJOR >= 3
    mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA256);
    return mbedtls_rsa_rsaes_oaep_decrypt(rsa, mbedtls_ctr_drbg_random, ctr, NULL, 0, olen, in, out, out_max);
#else
    mbedtls_rsa_set_padding(rsa, MBEDTLS_RSA_PKCS_V21, MBEDTLS_MD_SHA256);
    return mbedtls_rsa_rsaes_oaep_decrypt(rsa, mbedtls_ctr_drbg_random, ctr, MBEDTLS_RSA_PRIVATE, NULL, 0, olen, in, out, out_max);
#endif
}

int init_network(void) {
    sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON);
    sceUtilityLoadNetModule(PSP_NET_MODULE_INET);
    if (sceNetInit(128 * 1024, 42, 4 * 1024, 42, 4 * 1024) < 0) return -1;
    if (sceNetInetInit() < 0) return -2;
    if (sceNetResolverInit() < 0) return -3;
    if (sceNetApctlInit(0x8000, 48) < 0) return -4;
    if (sceNetApctlConnect(1) < 0) return -5;

    int state = 0;
    while (!exit_request) {
        sceNetApctlGetState(&state);
        if (state == 4) return 0;
        sceKernelDelayThread(200 * 1000);
    }
    return -6;
}

int main(void) {
    setup_callbacks();
    pspDebugScreenInit();
    printf("1. Connecting to Wi-Fi...\n");

    if (init_network() < 0) {
        printf("Wi-Fi failed! Check PPSSPP / PSP WLAN settings.\n");
        sceKernelDelayThread(3 * 1000 * 1000);
        sceKernelExitGame();
        return 0;
    }
    printf("Wi-Fi Connected!\n");
    printf("2. Generating RSA key & Discord QR...\n");

    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr;
    mbedtls_pk_context pk;
    mbedtls_entropy_init(&entropy);
    mbedtls_entropy_add_source(&entropy, psp_entropy_source, NULL, 32, MBEDTLS_ENTROPY_SOURCE_STRONG);
    mbedtls_ctr_drbg_init(&ctr);
    mbedtls_ctr_drbg_seed(&ctr, mbedtls_entropy_func, &entropy, (const unsigned char *)"pspDiscord", 10);

    mbedtls_pk_init(&pk);
    mbedtls_pk_setup(&pk, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA));
    mbedtls_rsa_gen_key(mbedtls_pk_rsa(pk), mbedtls_ctr_drbg_random, &ctr, 2048, 65537);

    unsigned char der_buf[512];
    int der_len = mbedtls_pk_write_pubkey_der(&pk, der_buf, sizeof(der_buf));
    unsigned char *der_start = der_buf + sizeof(der_buf) - der_len;
    unsigned char pub_b64[700];
    size_t b64_len = 0;
    mbedtls_base64_encode(pub_b64, sizeof(pub_b64), &b64_len, der_start, (size_t)der_len);

    int sock = -1;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    if (connect_host_tls("remote-auth-gateway.discord.gg", 443, &sock, &ssl, &conf, &ctr) < 0) {
        printf("Failed to reach Discord Remote Auth Gateway.\n");
        sceKernelDelayThread(4 * 1000 * 1000);
        sceKernelExitGame();
        return 0;
    }

    char ws_req[512];
    snprintf(ws_req, sizeof(ws_req),
        "GET /?v=2 HTTP/1.1\r\n"
        "Host: remote-auth-gateway.discord.gg\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Origin: https://%s\r\n"
        "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        "Sec-WebSocket-Version: 13\r\n\r\n",
        "discord.com");
    mbedtls_ssl_write(&ssl, (const unsigned char *)ws_req, strlen(ws_req));

    char http_hdr[1024];
    int hlen = mbedtls_ssl_read(&ssl, (unsigned char *)http_hdr, sizeof(http_hdr) - 1);
    if (hlen <= 0) {
        printf("Discord Gateway closed connection.\n");
        sceKernelDelayThread(4 * 1000 * 1000);
        sceKernelExitGame();
        return 0;
    }
    http_hdr[hlen] = '\0';
    if (!strstr(http_hdr, "101")) {
        printf("Discord Gateway rejected WebSocket upgrade.\n");
        sceKernelDelayThread(4 * 1000 * 1000);
        sceKernelExitGame();
        return 0;
    }

    char msg[4096];
    ws_recv_text(&ssl, msg, sizeof(msg));

    char init_msg[1024];
    snprintf(init_msg, sizeof(init_msg), "{\"op\":\"init\",\"encoded_public_key\":\"%s\"}", pub_b64);
    ws_send_text(&ssl, init_msg);

    while (!exit_request) {
        if (ws_recv_text(&ssl, msg, sizeof(msg)) <= 0) break;

        if (strstr(msg, "\"pending_remote_init\"")) {
            char fp[128], qr_url[192];
            if (extract_json_str(msg, "fingerprint", fp, sizeof(fp))) {
                snprintf(qr_url, sizeof(qr_url), "https://%s/ra/%s", "discord.com", fp);
                qr_encode(qr_url);
                pspDebugScreenClear();
                printf("Scan this QR code with Discord Mobile App:\n");
                draw_qr_clean();
            }
        } else if (strstr(msg, "\"nonce_proof\"")) {
            char enc_nonce[512], proof_b64[128], reply[256];
            unsigned char raw_nonce[512], dec_nonce[256], hash[32];
            if (extract_json_str(msg, "encrypted_nonce", enc_nonce, sizeof(enc_nonce))) {
                size_t rlen = 0, olen = 0;
                mbedtls_base64_decode(raw_nonce, sizeof(raw_nonce), &rlen, (const unsigned char *)enc_nonce, strlen(enc_nonce));
                rsa_oaep_decrypt_compat(mbedtls_pk_rsa(pk), &ctr, raw_nonce, dec_nonce, sizeof(dec_nonce), &olen);
                mbedtls_sha256(dec_nonce, olen, hash, 0);
                mbedtls_base64_encode((unsigned char *)proof_b64, sizeof(proof_b64), &olen, hash, 32);
                for (size_t i = 0; i < olen; i++) {
                    if (proof_b64[i] == '+') proof_b64[i] = '-';
                    else if (proof_b64[i] == '/') proof_b64[i] = '_';
                    else if (proof_b64[i] == '=') { proof_b64[i] = '\0'; break; }
                }
                snprintf(reply, sizeof(reply), "{\"op\":\"nonce_proof\",\"proof\":\"%s\"}", proof_b64);
                ws_send_text(&ssl, reply);
            }
        } else if (strstr(msg, "\"finish\"")) {
            char enc_tok[1024];
            unsigned char raw_tok[512];
            if (extract_json_str(msg, "encrypted_token", enc_tok, sizeof(enc_tok))) {
                size_t rlen = 0, olen = 0;
                mbedtls_base64_decode(raw_tok, sizeof(raw_tok), &rlen, (const unsigned char *)enc_tok, strlen(enc_tok));
                rsa_oaep_decrypt_compat(mbedtls_pk_rsa(pk), &ctr, raw_tok, (unsigned char *)discord_token, sizeof(discord_token) - 1, &olen);
                discord_token[olen] = '\0';
                break;
            }
        }
    }

    pspDebugScreenClear();
    if (discord_token[0] != '\0') {
        printf("Discord Connected!\nToken acquired (%d chars).\n", (int)strlen(discord_token));
    } else {
        printf("QR Login timed out or closed.\n");
    }

    while (!exit_request) {
        sceKernelDelayThread(100 * 1000);
    }

    sceNetApctlTerm();
    sceNetResolverTerm();
    sceNetInetTerm();
    sceNetTerm();
    sceKernelExitGame();
    return 0;
}
