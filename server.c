#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#ifndef PORT
#define PORT 8080
#endif
#define MAXC 64
#define BUF 4096
#define MAXMSG 2000
#define NAMELEN 64

typedef struct {
    int fd, ws, dead;
    size_t len;
    char name[NAMELEN];
    unsigned char buf[BUF];
} Client;

static Client c[MAXC];

static uint32_t rol(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

/* n must be below 120 bytes: enough for the handshake key */
static void sha1(const unsigned char *d, size_t n, unsigned char out[20]) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    unsigned char m[128] = {0};
    size_t total = n + 9 <= 64 ? 64 : 128;
    memcpy(m, d, n);
    m[n] = 0x80;
    for (int i = 0; i < 8; i++) m[total - 1 - i] = (unsigned char)(((uint64_t)n * 8) >> (8 * i));
    for (size_t o = 0; o < total; o += 64) {
        uint32_t w[80], a = h[0], b = h[1], x = h[2], y = h[3], e = h[4];
        for (int i = 0; i < 16; i++)
            w[i] = (uint32_t)m[o+4*i] << 24 | (uint32_t)m[o+4*i+1] << 16 | (uint32_t)m[o+4*i+2] << 8 | m[o+4*i+3];
        for (int i = 16; i < 80; i++) w[i] = rol(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20)      { f = (b & x) | (~b & y);          k = 0x5A827999; }
            else if (i < 40) { f = b ^ x ^ y;                   k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & x) | (b & y) | (x & y); k = 0x8F1BBCDC; }
            else             { f = b ^ x ^ y;                   k = 0xCA62C1D6; }
            uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = y; y = x; x = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += x; h[3] += y; h[4] += e;
    }
    for (int i = 0; i < 20; i++) out[i] = (unsigned char)(h[i/4] >> (24 - 8 * (i % 4)));
}

static void base64(const unsigned char *d, size_t n, char *out) {
    const char *t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)d[i] << 16;
        if (i + 1 < n) v |= (uint32_t)d[i+1] << 8;
        if (i + 2 < n) v |= d[i+2];
        *out++ = t[v >> 18];
        *out++ = t[(v >> 12) & 63];
        *out++ = i + 1 < n ? t[(v >> 6) & 63] : '=';
        *out++ = i + 2 < n ? t[v & 63] : '=';
    }
    *out = 0;
}

static void send_all(Client *p, const void *data, size_t n) {
    const char *d = data;
    while (n && !p->dead) {
        ssize_t r = send(p->fd, d, n, 0);
        if (r <= 0) { p->dead = 1; return; }
        d += r; n -= (size_t)r;
    }
}

static void send_frame(Client *p, int op, const void *data, size_t n) {
    unsigned char h[4] = {(unsigned char)(0x80 | op)};
    size_t hl = 2;
    if (n < 126) h[1] = (unsigned char)n;
    else { h[1] = 126; h[2] = (unsigned char)(n >> 8); h[3] = (unsigned char)n; hl = 4; }
    send_all(p, h, hl);
    send_all(p, data, n);
}

static void broadcast(const char *s) {
    for (int i = 0; i < MAXC; i++)
        if (c[i].fd >= 0 && c[i].name[0]) send_frame(&c[i], 1, s, strlen(s));
}

static void send_users(void) {
    char s[MAXC * NAMELEN + 2] = "U";
    size_t n = 1;
    for (int i = 0; i < MAXC; i++)
        if (c[i].fd >= 0 && c[i].name[0])
            n += (size_t)snprintf(s + n, sizeof s - n, "\t%s", c[i].name);
    broadcast(s);
}

static void drop(Client *p) {
    char s[NAMELEN + 4] = "";
    if (p->name[0]) snprintf(s, sizeof s, "L\t%s", p->name);
    close(p->fd);
    p->fd = -1;
    p->name[0] = 0;
    if (s[0]) { broadcast(s); send_users(); }
}

static int utf8_ok(const unsigned char *s, size_t n) {
    for (size_t i = 0; i < n;) {
        unsigned char b = s[i];
        int k = b < 0x80 ? 0 : (b >= 0xC2 && b <= 0xDF) ? 1 : (b & 0xF0) == 0xE0 ? 2 : (b >= 0xF0 && b <= 0xF4) ? 3 : -1;
        if (k < 0 || i + (size_t)k >= n) return 0;
        for (int j = 1; j <= k; j++) if ((s[i+j] & 0xC0) != 0x80) return 0;
        if ((b == 0xE0 && s[i+1] < 0xA0) || (b == 0xED && s[i+1] > 0x9F) ||
            (b == 0xF0 && s[i+1] < 0x90) || (b == 0xF4 && s[i+1] > 0x8F)) return 0;
        i += (size_t)k + 1;
    }
    return 1;
}

static void on_text(Client *p, char *t, size_t n) {
    if (!utf8_ok((unsigned char *)t, n)) { p->dead = 1; return; }
    for (size_t i = 0; i < n; i++) if ((unsigned char)t[i] < 32) t[i] = ' ';
    t[n] = 0;
    if (!n) return;
    char s[MAXMSG + NAMELEN + 8];
    if (!p->name[0]) {
        size_t k = n < NAMELEN - 1 ? n : NAMELEN - 1;
        while (k && ((unsigned char)t[k] & 0xC0) == 0x80) k--;
        memcpy(p->name, t, k);
        p->name[k] = 0;
        snprintf(s, sizeof s, "J\t%s", p->name);
        broadcast(s);
        send_users();
    } else {
        snprintf(s, sizeof s, "M\t%s\t%s", p->name, t);
        broadcast(s);
    }
}

static void read_frames(Client *p) {
    while (!p->dead && p->len >= 2) {
        unsigned char *b = p->buf;
        int fin = b[0] & 0x80, op = b[0] & 0x0F;
        size_t n = b[1] & 0x7F, h = 2;
        if (!fin || (b[0] & 0x70) || !(b[1] & 0x80) || n == 127) { p->dead = 1; return; }
        if (n == 126) {
            if (p->len < 4) return;
            n = (size_t)b[2] << 8 | b[3];
            h = 4;
        }
        if (n > MAXMSG) { p->dead = 1; return; }
        if (p->len < h + 4 + n) return;
        char data[MAXMSG + 1];
        for (size_t i = 0; i < n; i++) data[i] = (char)(b[h + 4 + i] ^ b[h + i % 4]);
        if (op == 1) on_text(p, data, n);
        else if (op == 8) { send_frame(p, 8, data, n < 2 ? 0 : 2); p->dead = 1; }
        else if (op == 9 && n < 126) send_frame(p, 10, data, n);
        else if (op != 10) p->dead = 1;
        size_t used = h + 4 + n;
        memmove(p->buf, p->buf + used, p->len - used);
        p->len -= used;
    }
}

static const char *header(const char *req, const char *name) {
    size_t n = strlen(name);
    for (const char *l = strstr(req, "\r\n"); l; l = strstr(l + 2, "\r\n"))
        if (!strncasecmp(l + 2, name, n)) {
            const char *v = l + 2 + n;
            while (*v == ' ') v++;
            return v;
        }
    return NULL;
}

static void serve_file(Client *p, const char *path) {
    static const char *files[][3] = {
        {"/", "index.html", "text/html"}, {"/style.css", "style.css", "text/css"},
        {"/script.js", "script.js", "text/javascript"}};
    for (int i = 0; i < 3; i++) {
        if (strcmp(path, files[i][0])) continue;
        FILE *f = fopen(files[i][1], "rb");
        if (!f) break;
        char body[16384], h[256];
        size_t n = fread(body, 1, sizeof body, f);
        fclose(f);
        int hl = snprintf(h, sizeof h, "HTTP/1.1 200 OK\r\nContent-Type: %s; charset=utf-8\r\n"
                          "Content-Length: %zu\r\nConnection: close\r\n\r\n", files[i][2], n);
        send_all(p, h, (size_t)hl);
        send_all(p, body, n);
        return;
    }
    const char *nf = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    send_all(p, nf, strlen(nf));
}

static void read_http(Client *p) {
    p->buf[p->len] = 0;
    char *req = (char *)p->buf, *end = strstr(req, "\r\n\r\n"), path[128];
    if (!end) { if (p->len >= BUF - 1) p->dead = 1; return; }
    if (sscanf(req, "GET %127s", path) != 1) { p->dead = 1; return; }
    const char *key = header(req, "Sec-WebSocket-Key:");
    if (!key) { serve_file(p, path); p->dead = 1; return; }
    size_t kl = strcspn(key, " \r");
    if (kl != 24) { p->dead = 1; return; }
    char join[64], accept[32], res[256];
    unsigned char digest[20];
    snprintf(join, sizeof join, "%.24s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
    sha1((unsigned char *)join, strlen(join), digest);
    base64(digest, 20, accept);
    int n = snprintf(res, sizeof res, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                     "Connection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n", accept);
    send_all(p, res, (size_t)n);
    p->ws = 1;
    size_t used = (size_t)(end + 4 - req);
    memmove(p->buf, p->buf + used, p->len - used);
    p->len -= used;
    read_frames(p);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    int s = socket(AF_INET, SOCK_STREAM, 0), yes = 1;
    if (s < 0) { perror("socket"); return 1; }
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(PORT);
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0) {
        fprintf(stderr, "Порт %d нээж чадсангүй: %s\n", PORT, strerror(errno));
        return 1;
    }
    if (listen(s, 16) < 0) { perror("listen"); return 1; }
    for (int i = 0; i < MAXC; i++) c[i].fd = -1;
    printf("Сервер аслаа: http://localhost:%d\n", PORT);
    fflush(stdout);

    for (;;) {
        struct pollfd f[MAXC + 1];
        f[0] = (struct pollfd){s, POLLIN, 0};
        for (int i = 0; i < MAXC; i++) f[i+1] = (struct pollfd){c[i].fd, POLLIN, 0};
        if (poll(f, MAXC + 1, -1) < 0) {
            if (errno == EINTR) continue;
            perror("poll");
            return 1;
        }
        for (int i = 0; i < MAXC; i++) {
            Client *p = &c[i];
            if (p->fd < 0 || !(f[i+1].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t r = recv(p->fd, p->buf + p->len, BUF - 1 - p->len, 0);
            if (r <= 0) { p->dead = 1; continue; }
            p->len += (size_t)r;
            if (p->ws) read_frames(p); else read_http(p);
        }
        for (int i = 0; i < MAXC; i++)
            if (c[i].fd >= 0 && c[i].dead) { drop(&c[i]); i = -1; }
        if (f[0].revents & POLLIN) {
            int fd = accept(s, NULL, NULL), i = 0;
            if (fd < 0) continue;
            while (i < MAXC && c[i].fd >= 0) i++;
            if (i == MAXC) { close(fd); continue; }
            struct timeval tv = {1, 0};
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
            memset(&c[i], 0, sizeof c[i]);
            c[i].fd = fd;
        }
    }
}
