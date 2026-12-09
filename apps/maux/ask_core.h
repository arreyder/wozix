/* ask_core.h -- pure C JSON prompt escaping, Ollama request building, the
 * "response" extractor and 80-column word wrap for the ask client (A2-674).
 * No malloc and no <stdio.h>: every function writes into the caller's buffer,
 * so the host test checks the exact bytes. A UTF-8 -> ASCII fallback turns any
 * byte >= 0x80 into '?'.
 */
#ifndef ASK_CORE_H
#define ASK_CORE_H

#include <string.h>

/* Append n bytes to out[*o] (NUL-terminated). Returns 0, or -1 when full. */
static int ask_app(char *out, int cap, int *o, const char *s, int n)
{
    int i;

    for (i = 0; i < n; i++) {
        if (*o + 1 >= cap)
            return -1;
        out[(*o)++] = s[i];
    }
    out[*o] = '\0';
    return 0;
}

/* JSON string escape (the surrounding quotes are the caller's): ", \, \n, \r,
 * \t and every other control byte as \u00XX; >= 0x80 becomes '?'. Returns the
 * stored length or -1 when it does not fit. */
int ask_json_escape(const char *s, int n, char *out, int cap)
{
    static const char hex[] = "0123456789abcdef";
    int i, o = 0;

    if (!s || !out || cap < 1)
        return -1;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"') {
            if (ask_app(out, cap, &o, "\\\"", 2) < 0) return -1;
        } else if (c == '\\') {
            if (ask_app(out, cap, &o, "\\\\", 2) < 0) return -1;
        } else if (c == '\n') {
            if (ask_app(out, cap, &o, "\\n", 2) < 0) return -1;
        } else if (c == '\r') {
            if (ask_app(out, cap, &o, "\\r", 2) < 0) return -1;
        } else if (c == '\t') {
            if (ask_app(out, cap, &o, "\\t", 2) < 0) return -1;
        } else if (c < 0x20) {
            char e[6];
            e[0] = '\\'; e[1] = 'u'; e[2] = '0'; e[3] = '0';
            e[4] = hex[(c >> 4) & 0x0F]; e[5] = hex[c & 0x0F];
            if (ask_app(out, cap, &o, e, 6) < 0) return -1;
        } else {
            char ch = (c >= 0x80) ? '?' : (char)c;
            if (ask_app(out, cap, &o, &ch, 1) < 0) return -1;
        }
    }
    out[o] = '\0';
    return o;
}

/* Append a NUL-terminated string JSON-escaped. Returns 0 or -1. */
static int ask_app_esc(char *out, int cap, int *o, const char *s)
{
    int n = (int)strlen(s);

    if (ask_json_escape(s, n, out + *o, cap - *o) < 0)
        return -1;
    *o += (int)strlen(out + *o);
    return 0;
}

/* Build the Ollama /api/generate body:
 *   {"model":"<m>","prompt":"<p>","stream":false}
 * Returns the length or -1. No malloc and no <stdio.h>. */
int ask_request(const char *model, const char *prompt, char *out, int cap)
{
    int o = 0;

    if (!out || cap < 1)
        return -1;
    out[0] = '\0';
    if (ask_app(out, cap, &o, "{\"model\":\"", 10) < 0)
        return -1;
    if (ask_app_esc(out, cap, &o, model ? model : "") < 0)
        return -1;
    if (ask_app(out, cap, &o, "\",\"prompt\":\"", 12) < 0)
        return -1;
    if (ask_app_esc(out, cap, &o, prompt ? prompt : "") < 0)
        return -1;
    if (ask_app(out, cap, &o, "\",\"stream\":false}", 17) < 0)
        return -1;
    return o;
}

/* Find the value of "response" in a JSON object and decode the string into
 * out. \n \t \r \" \\ \/ and \uXXXX are decoded; >= 0x80 becomes '?'. Returns
 * the length, or -1 when the key is missing or the value does not fit. */
int ask_response(const char *json, int n, char *out, int cap)
{
    int i = 0, o = 0;

    if (!json || !out || cap < 1)
        return -1;
    for (i = 0; i + 10 <= n; i++)
        if (json[i] == '"' && memcmp(json + i, "\"response\"", 10) == 0)
            break;
    if (i + 10 > n)
        return -1;
    i += 10;
    while (i < n && (json[i] == ' ' || json[i] == '\t'))
        i++;
    if (i >= n || json[i] != ':')
        return -1;
    i++;
    while (i < n && (json[i] == ' ' || json[i] == '\t'))
        i++;
    if (i >= n || json[i] != '"')
        return -1;
    i++;
    while (i < n && json[i] != '"') {
        char c = json[i];
        if (c == '\\' && i + 1 < n) {
            char e = json[i + 1];
            i += 2;
            if (e == 'n') c = '\n';
            else if (e == 't') c = '\t';
            else if (e == 'r') c = '\r';
            else if (e == '"') c = '"';
            else if (e == '\\') c = '\\';
            else if (e == '/') c = '/';
            else if (e == 'b') c = '\b';
            else if (e == 'f') c = '\f';
            else if (e == 'u') {
                unsigned v = 0;
                int k;
                for (k = 0; k < 4 && i < n; k++, i++) {
                    char h = json[i];
                    unsigned d;
                    if (h >= '0' && h <= '9') d = (unsigned)(h - '0');
                    else if (h >= 'a' && h <= 'f') d = (unsigned)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') d = (unsigned)(h - 'A' + 10);
                    else break;
                    v = v * 16u + d;
                }
                c = (v > 0 && v < 0x80) ? (char)v : '?';
            } else c = e;
        } else {
            i++;
            if ((unsigned char)c >= 0x80)
                c = '?';
        }
        if (o + 1 >= cap)
            return -1;
        out[o++] = c;
    }
    out[o] = '\0';
    return o;
}

/* Word-wrap src to at most `cols` columns, preserving explicit newlines. The
 * space before a word that would overflow starts a new line; a word longer
 * than cols is left on one line. Returns the stored length or -1. */
int ask_wrap(const char *src, int n, int cols, char *out, int cap)
{
    int i = 0, o = 0, col = 0;

    if (!src || !out || cap < 1 || cols < 1)
        return -1;
    while (i < n) {
        if (src[i] == '\n') {
            if (o + 1 >= cap) return -1;
            out[o++] = '\n';
            col = 0;
            i++;
            continue;
        }
        if (src[i] == ' ' || src[i] == '\t') {
            int j = i, wl = 0;
            while (j < n && (src[j] == ' ' || src[j] == '\t'))
                j++;
            while (j + wl < n && src[j + wl] != ' ' && src[j + wl] != '\t' && src[j + wl] != '\n')
                wl++;
            if (col > 0 && wl > 0 && col + 1 + wl > cols) {
                if (o + 1 >= cap) return -1;
                out[o++] = '\n';
                col = 0;
                i = j;
                continue;
            }
            if (o + 1 >= cap) return -1;
            out[o++] = ' ';
            col++;
            i++;
            continue;
        }
        {
            int ws = i, wl = 0, k;
            while (i < n && src[i] != ' ' && src[i] != '\t' && src[i] != '\n')
                i++;
            wl = i - ws;
            for (k = 0; k < wl; k++) {
                char c = src[ws + k];
                if (o + 1 >= cap) return -1;
                out[o++] = ((unsigned char)c >= 0x80) ? '?' : c;
            }
            col += wl;
        }
    }
    out[o] = '\0';
    return o;
}

#endif /* ASK_CORE_H */
