#ifndef JSON_UTILS_H
#define JSON_UTILS_H

#include <stddef.h>

/* Escape src into out (JSON string); returns bytes written excluding NUL, or -1 on overflow */
int json_escape_string(const char *src, char *out, size_t out_cap);

/* Append key:"escaped_value" to buf at offset *len; updates *len */
int json_append_kv_str(char *buf, size_t cap, size_t *len, const char *key, const char *value);

int json_append_kv_int(char *buf, size_t cap, size_t *len, const char *key, long long value);

int json_append_kv_bool(char *buf, size_t cap, size_t *len, const char *key, int truth);

/* Parse helpers: find "key": then string, int, or int array [a,b,c] */
int json_get_str(const char *json, const char *key, char *out, size_t outsz);

int json_get_int(const char *json, const char *key, int *out);

/* Parse parallel arrays "question_ids":[1,2] and "answer_ids":[3,4] — max pairs */
#define JSON_MAX_PAIRS 64
int json_get_int_pairs(const char *json,
                       const char *key_q,
                       const char *key_a,
                       int *q_ids,
                       int *a_ids,
                       int *count);

#endif
