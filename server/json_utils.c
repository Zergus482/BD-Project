#include "json_utils.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

/* Экранирует строку по правилам JSON и оборачивает результат в двойные кавычки. */
int json_escape_string(const char *src, char *out, size_t out_cap) {
    size_t j = 0;
    if (!src || !out || out_cap < 3)
        return -1;
    out[j++] = '"';
    for (size_t i = 0; src[i] && j + 2 < out_cap; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            if (j + 3 >= out_cap)
                return -1;
            out[j++] = '\\';
            out[j++] = (char)c;
        } else if (c < 32) {
            if (j + 7 >= out_cap)
                return -1;
            j += (size_t)snprintf(out + j, out_cap - j, "\\u%04x", c);
        } else {
            out[j++] = (char)c;
        }
    }
    if (j + 1 >= out_cap)
        return -1;
    out[j++] = '"';
    out[j] = '\0';
    return (int)j;
}

/* Добавляет сырую подстроку в буфер-конструктор JSON с контролем переполнения. */
static int append_raw(char *buf, size_t cap, size_t *len, const char *s) {
    size_t L = strlen(s);
    if (*len + L >= cap)
        return -1;
    memcpy(buf + *len, s, L);
    *len += L;
    buf[*len] = '\0';
    return 0;
}

/* Добавляет в JSON-объект пару "key":"value" с экранированием значения. */
int json_append_kv_str(char *buf, size_t cap, size_t *len, const char *key, const char *value) {
    char esc[4096];
    if (!value)
        value = "";
    if (json_escape_string(value, esc, sizeof esc) < 0)
        return -1;
    char tmp[4600];
    snprintf(tmp, sizeof tmp, "\"%s\":%s", key, esc);
    if (*len > 0) {
        if (append_raw(buf, cap, len, ",") < 0)
            return -1;
    }
    return append_raw(buf, cap, len, tmp);
}

/* Добавляет в JSON-объект пару "key":number. */
int json_append_kv_int(char *buf, size_t cap, size_t *len, const char *key, long long value) {
    char tmp[128];
    snprintf(tmp, sizeof tmp, "\"%s\":%lld", key, value);
    if (*len > 0) {
        if (append_raw(buf, cap, len, ",") < 0)
            return -1;
    }
    return append_raw(buf, cap, len, tmp);
}

/* Добавляет в JSON-объект пару "key":true/false. */
int json_append_kv_bool(char *buf, size_t cap, size_t *len, const char *key, int truth) {
    char tmp[128];
    snprintf(tmp, sizeof tmp, "\"%s\":%s", key, truth ? "true" : "false");
    if (*len > 0) {
        if (append_raw(buf, cap, len, ",") < 0)
            return -1;
    }
    return append_raw(buf, cap, len, tmp);
}

/* Пропускает пробельные символы при разборе JSON-строки. */
static const char *skip_ws(const char *p) {
    while (*p && isspace((unsigned char)*p))
        p++;
    return p;
}

/* Ищет ключ верхнего уровня и возвращает указатель на начало его значения. */
static const char *find_key(const char *json, const char *key) {
    char pattern[128];
    snprintf(pattern, sizeof pattern, "\"%s\"", key);
    const char *p = strstr(json, pattern);
    if (!p)
        return NULL;
    p += strlen(pattern);
    p = skip_ws(p);
    if (*p != ':')
        return NULL;
    p++;
    return skip_ws(p);
}

/* Извлекает строковое значение по ключу в плоском JSON-объекте. */
int json_get_str(const char *json, const char *key, char *out, size_t outsz) {
    const char *p = find_key(json, key);
    if (!p || *p != '"')
        return -1;
    p++;
    size_t j = 0;
    while (*p && j + 1 < outsz) {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'n')
                out[j++] = '\n';
            else if (*p == 't')
                out[j++] = '\t';
            else if (*p == 'r')
                out[j++] = '\r';
            else
                out[j++] = *p;
            p++;
            continue;
        }
        if (*p == '"') {
            out[j] = '\0';
            return 0;
        }
        out[j++] = *p++;
    }
    return -1;
}

/* Извлекает целое значение по ключу (поддерживает и "123", и 123). */
int json_get_int(const char *json, const char *key, int *out) {
    const char *p = find_key(json, key);
    if (!p)
        return -1;
    if (*p == '"') {
        p++;
        char tmp[64];
        size_t i = 0;
        while (*p && *p != '"' && i + 1 < sizeof tmp)
            tmp[i++] = *p++;
        tmp[i] = '\0';
        return sscanf(tmp, "%d", out) == 1 ? 0 : -1;
    }
    return sscanf(p, "%d", out) == 1 ? 0 : -1;
}

/* Разбирает массив целых чисел формата [1,2,3]. */
static int parse_int_array(const char *p, int *vals, int max_n, int *n_out) {
    if (*p != '[')
        return -1;
    p++;
    int n = 0;
    for (;;) {
        p = skip_ws(p);
        if (*p == ']') {
            *n_out = n;
            return 0;
        }
        if (n >= max_n)
            return -1;
        int v = 0;
        int sign = 1;
        if (*p == '-') {
            sign = -1;
            p++;
        }
        if (!isdigit((unsigned char)*p))
            return -1;
        while (isdigit((unsigned char)*p)) {
            v = v * 10 + (*p - '0');
            p++;
        }
        vals[n++] = v * sign;
        p = skip_ws(p);
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == ']') {
            *n_out = n;
            return 0;
        }
        return -1;
    }
}

/* Извлекает две параллельные массивные пары question_ids/answer_ids одинаковой длины. */
int json_get_int_pairs(const char *json,
                       const char *key_q,
                       const char *key_a,
                       int *q_ids,
                       int *a_ids,
                       int *count) {
    const char *pq = find_key(json, key_q);
    const char *pa = find_key(json, key_a);
    if (!pq || !pa)
        return -1;
    int nq = 0, na = 0;
    if (parse_int_array(pq, q_ids, JSON_MAX_PAIRS, &nq) < 0)
        return -1;
    if (parse_int_array(pa, a_ids, JSON_MAX_PAIRS, &na) < 0)
        return -1;
    if (nq != na || nq == 0)
        return -1;
    *count = nq;
    return 0;
}
