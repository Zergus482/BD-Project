/*
 * LMS TCP JSON server (single-file build).
 * Build example:
 *   gcc -O2 lms_server_single.c -lpq -o lms_server
 */

#include <ctype.h>
#include <errno.h>
#if defined(__has_include)
#if __has_include(<libpq-fe.h>)
#include <libpq-fe.h>
#elif __has_include(<postgresql/libpq-fe.h>)
#include <postgresql/libpq-fe.h>
#else
#error "libpq-fe.h not found. Install libpq headers or set include path."
#endif
#else
#include <libpq-fe.h>
#endif
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET socket_t;
#define CLOSESOCK(s) closesocket(s)
#define SOCKERR WSAGetLastError()
static int winsock_ready = 0;
/* Initializes WinSock once before socket operations on Windows. */
static void winsock_once(void) {
    if (!winsock_ready) {
        WSADATA w;
        if (WSAStartup(MAKEWORD(2, 2), &w) != 0) {
            fprintf(stderr, "WSAStartup failed\n");
            exit(1);
        }
        winsock_ready = 1;
    }
}
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int socket_t;
#define CLOSESOCK(s) close(s)
#define SOCKERR errno
#define INVALID_SOCKET (-1)
#define SOCKET_ERROR (-1)
/* No-op on non-Windows platforms. */
static void winsock_once(void) {}
#endif

#define MAX_LINE (256 * 1024)
#define DEFAULT_PORT 8765
#define JSON_MAX_PAIRS 64

/* ===== json_utils ===== */
/* Escapes text as a JSON string (with surrounding quotes). */
static int json_escape_string(const char *src, char *out, size_t out_cap) {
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

/* Skips whitespace characters while parsing JSON text. */
static const char *skip_ws(const char *p) {
    while (*p && isspace((unsigned char)*p))
        p++;
    return p;
}

/* Finds key in a flat JSON object and returns pointer to its value. */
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

/* Reads a string value by key from a flat JSON object. */
static int json_get_str(const char *json, const char *key, char *out, size_t outsz) {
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

/* Reads an integer value by key from a flat JSON object. */
static int json_get_int(const char *json, const char *key, int *out) {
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

/* Parses an integer array in JSON format like [1,2,3]. */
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

/* Reads two parallel integer arrays and validates equal non-zero length. */
static int json_get_int_pairs(const char *json,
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

/* ===== db ===== */
static PGconn *g_conn;
static char g_err[512];

/* Returns last database-layer error text. */
static const char *db_last_error(void) {
    return g_err[0] ? g_err : "unknown error";
}

/* Stores plain error text in the shared DB error buffer. */
static void set_err(const char *msg) {
    snprintf(g_err, sizeof g_err, "%s", msg ? msg : "error");
}

/* Stores libpq error text with operation context. */
static void set_err_pq(const char *ctx) {
    const char *e = PQerrorMessage(g_conn);
    snprintf(g_err, sizeof g_err, "%s: %s", ctx, e ? e : "?");
}

/* Opens PostgreSQL connection using provided conninfo. */
static int db_init(const char *conninfo) {
    g_conn = PQconnectdb(conninfo ? conninfo : "");
    if (PQstatus(g_conn) != CONNECTION_OK) {
        set_err_pq("PQconnectdb");
        PQfinish(g_conn);
        g_conn = NULL;
        return -1;
    }
    g_err[0] = '\0';
    return 0;
}

/* Closes PostgreSQL connection if it is open. */
static void db_shutdown(void) {
    if (g_conn) {
        PQfinish(g_conn);
        g_conn = NULL;
    }
}

/* Registers user and ensures a profile row exists. */
static int db_register_user(const char *name,
                            const char *email,
                            const char *password,
                            const char *role_name,
                            int *out_user_id) {
    if (!g_conn)
        return -1;
    const char *sql =
        "INSERT INTO users (name, email, password, role_id) "
        "SELECT $1, $2, $3, r.id FROM roles r WHERE r.name = $4 "
        "RETURNING id";
    const char *vals[4] = {name, email, password, role_name};
    int lens[4] = {0};
    int fmts[4] = {0};
    for (int i = 0; i < 4; i++)
        lens[i] = (int)strlen(vals[i]);
    PGresult *res = PQexecParams(g_conn, sql, 4, NULL, vals, lens, fmts, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK || PQntuples(res) < 1) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    *out_user_id = atoi(PQgetvalue(res, 0, 0));
    PQclear(res);

    const char *sql_prof =
        "INSERT INTO profiles (user_id, bio) VALUES ($1, '') ON CONFLICT (user_id) DO NOTHING";
    char uid[32];
    snprintf(uid, sizeof uid, "%d", *out_user_id);
    const char *pv[1] = {uid};
    int pl[1] = {(int)strlen(uid)};
    PGresult *r2 = PQexecParams(g_conn, sql_prof, 1, NULL, pv, pl, fmts, 0);
    if (PQresultStatus(r2) != PGRES_COMMAND_OK) {
        set_err(PQresultErrorMessage(r2));
        PQclear(r2);
        return -1;
    }
    PQclear(r2);
    g_err[0] = '\0';
    return 0;
}

/* Authenticates user and returns id, name and role. */
static int db_login(const char *email,
                    const char *password,
                    int *out_user_id,
                    char *out_name,
                    size_t name_cap,
                    char *out_role,
                    size_t role_cap) {
    if (!g_conn)
        return -1;
    const char *sql =
        "SELECT u.id, u.name, r.name FROM users u "
        "JOIN roles r ON r.id = u.role_id "
        "WHERE u.email = $1 AND u.password = $2";
    const char *vals[2] = {email, password};
    int lens[2] = {(int)strlen(email), (int)strlen(password)};
    int fmts[2] = {0, 0};
    PGresult *res = PQexecParams(g_conn, sql, 2, NULL, vals, lens, fmts, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK || PQntuples(res) < 1) {
        set_err("invalid credentials");
        PQclear(res);
        return -1;
    }
    *out_user_id = atoi(PQgetvalue(res, 0, 0));
    snprintf(out_name, name_cap, "%s", PQgetvalue(res, 0, 1));
    snprintf(out_role, role_cap, "%s", PQgetvalue(res, 0, 2));
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

/* Returns courses list as a JSON array. */
static int db_list_courses(char *json_out, size_t cap) {
    if (!g_conn)
        return -1;
    const char *sql =
        "SELECT c.id, c.title, c.description, u.name AS teacher "
        "FROM courses c JOIN users u ON u.id = c.teacher_id ORDER BY c.id";
    PGresult *res = PQexec(g_conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    size_t len = 0;
    json_out[len++] = '[';
    json_out[len] = '\0';
    int rows = PQntuples(res);
    for (int i = 0; i < rows; i++) {
        char piece[8192];
        char jt[2048], jd[4096], jtr[512];
        json_escape_string(PQgetvalue(res, i, 1), jt, sizeof jt);
        json_escape_string(PQgetvalue(res, i, 2), jd, sizeof jd);
        json_escape_string(PQgetvalue(res, i, 3), jtr, sizeof jtr);
        snprintf(piece,
                 sizeof piece,
                 "%s{\"id\":%s,\"title\":%s,\"description\":%s,\"teacher\":%s}",
                 (i > 0 ? "," : ""),
                 PQgetvalue(res, i, 0),
                 jt,
                 jd,
                 jtr);
        size_t pl = strlen(piece);
        if (len + pl + 2 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(json_out + len, piece, pl);
        len += pl;
        json_out[len] = '\0';
    }
    if (len + 2 >= cap) {
        PQclear(res);
        return -1;
    }
    json_out[len++] = ']';
    json_out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

/* Enrolls user to course (duplicate enrollment is ignored). */
static int db_enroll(int user_id, int course_id) {
    if (!g_conn)
        return -1;
    char u[32], c[32];
    snprintf(u, sizeof u, "%d", user_id);
    snprintf(c, sizeof c, "%d", course_id);
    const char *sql =
        "INSERT INTO enrollments (user_id, course_id) VALUES ($1::int, $2::int) "
        "ON CONFLICT (user_id, course_id) DO NOTHING";
    const char *vals[2] = {u, c};
    int lens[2] = {(int)strlen(u), (int)strlen(c)};
    int fmts[2] = {0, 0};
    PGresult *res = PQexecParams(g_conn, sql, 2, NULL, vals, lens, fmts, 0);
    if (PQresultStatus(res) != PGRES_COMMAND_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

/* Returns lessons of a course as a JSON array. */
static int db_list_lessons(int course_id, char *json_out, size_t cap) {
    if (!g_conn)
        return -1;
    char cid[32];
    snprintf(cid, sizeof cid, "%d", course_id);
    const char *sql =
        "SELECT l.id, l.title, l.content, m.title AS module_title, m.id AS module_id "
        "FROM lessons l "
        "JOIN modules m ON m.id = l.module_id "
        "WHERE m.course_id = $1::int "
        "ORDER BY m.id, l.id";
    const char *vals[1] = {cid};
    int lens[1] = {(int)strlen(cid)};
    int fmts[1] = {0};
    PGresult *res = PQexecParams(g_conn, sql, 1, NULL, vals, lens, fmts, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    size_t len = 0;
    json_out[len++] = '[';
    json_out[len] = '\0';
    int rows = PQntuples(res);
    for (int i = 0; i < rows; i++) {
        char jtitle[1024], jcontent[8192], jmod[1024];
        json_escape_string(PQgetvalue(res, i, 1), jtitle, sizeof jtitle);
        json_escape_string(PQgetvalue(res, i, 2), jcontent, sizeof jcontent);
        json_escape_string(PQgetvalue(res, i, 3), jmod, sizeof jmod);
        char piece[16384];
        snprintf(piece,
                 sizeof piece,
                 "%s{\"id\":%s,\"title\":%s,\"content\":%s,\"module_id\":%s,\"module_title\":%s}",
                 (i > 0 ? "," : ""),
                 PQgetvalue(res, i, 0),
                 jtitle,
                 jcontent,
                 PQgetvalue(res, i, 4),
                 jmod);
        size_t pl = strlen(piece);
        if (len + pl + 2 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(json_out + len, piece, pl);
        len += pl;
        json_out[len] = '\0';
    }
    json_out[len++] = ']';
    json_out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

/* Returns assignments of a course as a JSON array. */
static int db_list_assignments(int course_id, char *json_out, size_t cap) {
    if (!g_conn)
        return -1;
    char cid[32];
    snprintf(cid, sizeof cid, "%d", course_id);
    const char *sql =
        "SELECT id, description, to_char(deadline AT TIME ZONE 'UTC', 'YYYY-MM-DD\"T\"HH24:MI:SSZ') "
        "FROM assignments WHERE course_id = $1::int ORDER BY id";
    const char *vals[1] = {cid};
    int lens[1] = {(int)strlen(cid)};
    int fmts_a[1] = {0};
    PGresult *res = PQexecParams(g_conn, sql, 1, NULL, vals, lens, fmts_a, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    size_t len = 0;
    json_out[len++] = '[';
    json_out[len] = '\0';
    int rows = PQntuples(res);
    for (int i = 0; i < rows; i++) {
        char jd[4096];
        json_escape_string(PQgetvalue(res, i, 1), jd, sizeof jd);
        char piece[5000];
        snprintf(piece,
                 sizeof piece,
                 "%s{\"id\":%s,\"description\":%s,\"deadline\":\"%s\"}",
                 (i > 0 ? "," : ""),
                 PQgetvalue(res, i, 0),
                 jd,
                 PQgetvalue(res, i, 2));
        size_t pl = strlen(piece);
        if (len + pl + 2 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(json_out + len, piece, pl);
        len += pl;
        json_out[len] = '\0';
    }
    json_out[len++] = ']';
    json_out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

/* Creates or updates assignment submission for a user. */
static int db_submit_assignment(int user_id, int assignment_id, const char *file_url) {
    if (!g_conn)
        return -1;
    char u[32], a[32];
    snprintf(u, sizeof u, "%d", user_id);
    snprintf(a, sizeof a, "%d", assignment_id);
    const char *sql =
        "INSERT INTO submissions (assignment_id, user_id, file_url) VALUES ($2::int, $1::int, $3) "
        "ON CONFLICT (assignment_id, user_id) DO UPDATE SET file_url = EXCLUDED.file_url, "
        "submitted_at = NOW()";
    const char *vals[3] = {u, a, file_url};
    int lens[3] = {(int)strlen(u), (int)strlen(a), (int)strlen(file_url)};
    int fmts[3] = {0, 0, 0};
    PGresult *res = PQexecParams(g_conn, sql, 3, NULL, vals, lens, fmts, 0);
    if (PQresultStatus(res) != PGRES_COMMAND_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

/* Returns quiz, questions and answer options as one JSON object. */
static int db_get_quiz(int quiz_id, char *json_out, size_t cap) {
    if (!g_conn)
        return -1;
    char qid[32];
    snprintf(qid, sizeof qid, "%d", quiz_id);
    const char *sql_quiz = "SELECT id, title, course_id FROM quizzes WHERE id = $1::int";
    const char *qv[1] = {qid};
    int ql[1] = {(int)strlen(qid)};
    int qf[1] = {0};
    PGresult *rq = PQexecParams(g_conn, sql_quiz, 1, NULL, qv, ql, qf, 0);
    if (PQresultStatus(rq) != PGRES_TUPLES_OK || PQntuples(rq) < 1) {
        set_err("quiz not found");
        PQclear(rq);
        return -1;
    }
    const char *sql_q = "SELECT id, text FROM questions WHERE quiz_id = $1::int ORDER BY id";
    PGresult *questions = PQexecParams(g_conn, sql_q, 1, NULL, qv, ql, qf, 0);
    if (PQresultStatus(questions) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(questions));
        PQclear(questions);
        PQclear(rq);
        return -1;
    }
    char jtitle[1024];
    json_escape_string(PQgetvalue(rq, 0, 1), jtitle, sizeof jtitle);
    size_t len = 0;
    int n = snprintf(json_out,
                     cap,
                     "{\"quiz\":{\"id\":%s,\"title\":%s,\"course_id\":%s},\"questions\":[",
                     PQgetvalue(rq, 0, 0),
                     jtitle,
                     PQgetvalue(rq, 0, 2));
    if (n < 0 || (size_t)n >= cap) {
        PQclear(questions);
        PQclear(rq);
        return -1;
    }
    len = (size_t)n;
    PQclear(rq);

    int nq = PQntuples(questions);
    for (int i = 0; i < nq; i++) {
        char qtext[4096];
        json_escape_string(PQgetvalue(questions, i, 1), qtext, sizeof qtext);
        char head[4600];
        snprintf(head,
                 sizeof head,
                 "%s{\"id\":%s,\"text\":%s,\"answers\":[",
                 (i > 0 ? "," : ""),
                 PQgetvalue(questions, i, 0),
                 qtext);
        size_t hl = strlen(head);
        if (len + hl >= cap) {
            PQclear(questions);
            return -1;
        }
        memcpy(json_out + len, head, hl);
        len += hl;
        json_out[len] = '\0';

        char pqid[32];
        snprintf(pqid, sizeof pqid, "%s", PQgetvalue(questions, i, 0));
        const char *sql_a = "SELECT id, text FROM answers WHERE question_id = $1::int ORDER BY id";
        const char *av[1] = {pqid};
        int al[1] = {(int)strlen(pqid)};
        int af[1] = {0};
        PGresult *ans = PQexecParams(g_conn, sql_a, 1, NULL, av, al, af, 0);
        if (PQresultStatus(ans) != PGRES_TUPLES_OK) {
            set_err(PQresultErrorMessage(ans));
            PQclear(ans);
            PQclear(questions);
            return -1;
        }
        int na = PQntuples(ans);
        for (int j = 0; j < na; j++) {
            char atxt[1024];
            json_escape_string(PQgetvalue(ans, j, 1), atxt, sizeof atxt);
            char ap[1200];
            snprintf(ap,
                     sizeof ap,
                     "%s{\"id\":%s,\"text\":%s}",
                     (j > 0 ? "," : ""),
                     PQgetvalue(ans, j, 0),
                     atxt);
            size_t apl = strlen(ap);
            if (len + apl + 4 >= cap) {
                PQclear(ans);
                PQclear(questions);
                return -1;
            }
            memcpy(json_out + len, ap, apl);
            len += apl;
            json_out[len] = '\0';
        }
        PQclear(ans);
        if (len + 2 >= cap) {
            PQclear(questions);
            return -1;
        }
        json_out[len++] = ']';
        json_out[len++] = '}';
        json_out[len] = '\0';
    }
    PQclear(questions);
    if (len + 8 >= cap)
        return -1;
    memcpy(json_out + len, "]}", 2);
    len += 2;
    json_out[len] = '\0';
    g_err[0] = '\0';
    return 0;
}

/* Saves quiz answers and calculates correct/total score. */
static int db_submit_quiz(int user_id,
                          int quiz_id,
                          const int *question_ids,
                          const int *answer_ids,
                          int n_pairs,
                          int *correct_out,
                          int *total_out) {
    if (!g_conn || n_pairs <= 0)
        return -1;
    char uid[32], qz[32];
    snprintf(uid, sizeof uid, "%d", user_id);
    snprintf(qz, sizeof qz, "%d", quiz_id);

    const char *check =
        "SELECT COUNT(*) FROM questions q WHERE q.quiz_id = $2::int AND q.id = $1::int";
    for (int i = 0; i < n_pairs; i++) {
        char qid[32], quiz[32];
        snprintf(qid, sizeof qid, "%d", question_ids[i]);
        snprintf(quiz, sizeof quiz, "%d", quiz_id);
        const char *v[2] = {qid, quiz};
        int l[2] = {(int)strlen(qid), (int)strlen(quiz)};
        int zf[2] = {0, 0};
        PGresult *r = PQexecParams(g_conn, check, 2, NULL, v, l, zf, 0);
        if (PQresultStatus(r) != PGRES_TUPLES_OK || atoi(PQgetvalue(r, 0, 0)) < 1) {
            set_err("invalid question for quiz");
            PQclear(r);
            return -1;
        }
        PQclear(r);
    }

    const char *ans_ok = "SELECT COUNT(*) FROM answers WHERE id = $2::int AND question_id = $1::int";
    for (int i = 0; i < n_pairs; i++) {
        char qid[32], aid[32];
        snprintf(qid, sizeof qid, "%d", question_ids[i]);
        snprintf(aid, sizeof aid, "%d", answer_ids[i]);
        const char *av[2] = {qid, aid};
        int al[2] = {(int)strlen(qid), (int)strlen(aid)};
        int af[2] = {0, 0};
        PGresult *ar = PQexecParams(g_conn, ans_ok, 2, NULL, av, al, af, 0);
        if (PQresultStatus(ar) != PGRES_TUPLES_OK || atoi(PQgetvalue(ar, 0, 0)) < 1) {
            set_err("answer does not match question");
            PQclear(ar);
            return -1;
        }
        PQclear(ar);
    }

    const char *upsert =
        "INSERT INTO user_answers (user_id, question_id, answer_id) VALUES ($1::int, $2::int, $3::int) "
        "ON CONFLICT (user_id, question_id) DO UPDATE SET answer_id = EXCLUDED.answer_id";
    for (int i = 0; i < n_pairs; i++) {
        char u[32], qid[32], aid[32];
        snprintf(u, sizeof u, "%d", user_id);
        snprintf(qid, sizeof qid, "%d", question_ids[i]);
        snprintf(aid, sizeof aid, "%d", answer_ids[i]);
        const char *vv[3] = {u, qid, aid};
        int ll[3] = {(int)strlen(u), (int)strlen(qid), (int)strlen(aid)};
        int uf[3] = {0, 0, 0};
        PGresult *r = PQexecParams(g_conn, upsert, 3, NULL, vv, ll, uf, 0);
        if (PQresultStatus(r) != PGRES_COMMAND_OK) {
            set_err(PQresultErrorMessage(r));
            PQclear(r);
            return -1;
        }
        PQclear(r);
    }

    const char *sql_tot = "SELECT COUNT(*) FROM questions WHERE quiz_id = $1::int";
    const char *qv[1] = {qz};
    int ql[1] = {(int)strlen(qz)};
    int tf[1] = {0};
    PGresult *rt = PQexecParams(g_conn, sql_tot, 1, NULL, qv, ql, tf, 0);
    if (PQresultStatus(rt) != PGRES_TUPLES_OK) {
        PQclear(rt);
        return -1;
    }
    *total_out = atoi(PQgetvalue(rt, 0, 0));
    PQclear(rt);

    const char *sql_ok =
        "SELECT COUNT(*) FROM user_answers ua "
        "JOIN answers a ON a.id = ua.answer_id AND a.is_correct = TRUE "
        "JOIN questions q ON q.id = ua.question_id AND q.quiz_id = $2::int "
        "WHERE ua.user_id = $1::int";
    const char *v2[2] = {uid, qz};
    int l2[2] = {(int)strlen(uid), (int)strlen(qz)};
    int of[2] = {0, 0};
    PGresult *ro = PQexecParams(g_conn, sql_ok, 2, NULL, v2, l2, of, 0);
    if (PQresultStatus(ro) != PGRES_TUPLES_OK) {
        PQclear(ro);
        return -1;
    }
    *correct_out = atoi(PQgetvalue(ro, 0, 0));
    PQclear(ro);
    g_err[0] = '\0';
    return 0;
}

/* ===== handlers ===== */
/* Builds successful JSON response, optionally with extra fields. */
static void respond_ok(char *buf, size_t cap, const char *extra_kv) {
    if (!extra_kv || !*extra_kv)
        snprintf(buf, cap, "{\"ok\":true}");
    else
        snprintf(buf, cap, "{\"ok\":true,%s}", extra_kv);
}

/* Builds JSON error response with safe string escaping. */
static void respond_err(char *buf, size_t cap, const char *msg) {
    char esc[1024];
    if (json_escape_string(msg, esc, sizeof esc) < 0)
        snprintf(buf, cap, "{\"ok\":false,\"error\":\"internal\"}");
    else
        snprintf(buf, cap, "{\"ok\":false,\"error\":%s}", esc);
}

/* Routes one JSON request by action and produces one JSON response. */
static void handle_request(const char *json_line, char *response, size_t response_cap) {
    char action[64];
    if (json_get_str(json_line, "action", action, sizeof action) < 0) {
        respond_err(response, response_cap, "missing action");
        return;
    }

    if (strcmp(action, "register") == 0) {
        char name[256], email[256], password[256], role[64] = "student";
        if (json_get_str(json_line, "name", name, sizeof name) < 0 ||
            json_get_str(json_line, "email", email, sizeof email) < 0 ||
            json_get_str(json_line, "password", password, sizeof password) < 0) {
            respond_err(response, response_cap, "name, email, password required");
            return;
        }
        if (json_get_str(json_line, "role", role, sizeof role) < 0)
            snprintf(role, sizeof role, "student");
        int uid = 0;
        if (db_register_user(name, email, password, role, &uid) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        char extra[128];
        snprintf(extra, sizeof extra, "\"user_id\":%d", uid);
        respond_ok(response, response_cap, extra);
        return;
    }

    if (strcmp(action, "login") == 0) {
        char email[256], password[256], uname[256], role[64];
        if (json_get_str(json_line, "email", email, sizeof email) < 0 ||
            json_get_str(json_line, "password", password, sizeof password) < 0) {
            respond_err(response, response_cap, "email and password required");
            return;
        }
        int uid = 0;
        if (db_login(email, password, &uid, uname, sizeof uname, role, sizeof role) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        /* extra buffer is intentionally larger to avoid snprintf truncation warnings. */
        char jn[512], jr[256], extra[1024];
        json_escape_string(uname, jn, sizeof jn);
        json_escape_string(role, jr, sizeof jr);
        snprintf(extra, sizeof extra, "\"user_id\":%d,\"name\":%s,\"role\":%s", uid, jn, jr);
        respond_ok(response, response_cap, extra);
        return;
    }

    if (strcmp(action, "list_courses") == 0) {
        static char courses_json[262144];
        if (db_list_courses(courses_json, sizeof courses_json) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"courses\":%s}", courses_json);
        return;
    }

    if (strcmp(action, "enroll") == 0) {
        int user_id = 0, course_id = 0;
        if (json_get_int(json_line, "user_id", &user_id) < 0 ||
            json_get_int(json_line, "course_id", &course_id) < 0) {
            respond_err(response, response_cap, "user_id and course_id required");
            return;
        }
        if (db_enroll(user_id, course_id) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        respond_ok(response, response_cap, NULL);
        return;
    }

    if (strcmp(action, "list_lessons") == 0) {
        int course_id = 0;
        if (json_get_int(json_line, "course_id", &course_id) < 0) {
            respond_err(response, response_cap, "course_id required");
            return;
        }
        static char lessons_json[524288];
        if (db_list_lessons(course_id, lessons_json, sizeof lessons_json) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"lessons\":%s}", lessons_json);
        return;
    }

    if (strcmp(action, "list_assignments") == 0) {
        int course_id = 0;
        if (json_get_int(json_line, "course_id", &course_id) < 0) {
            respond_err(response, response_cap, "course_id required");
            return;
        }
        static char aj[131072];
        if (db_list_assignments(course_id, aj, sizeof aj) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"assignments\":%s}", aj);
        return;
    }

    if (strcmp(action, "submit_assignment") == 0) {
        int user_id = 0, assignment_id = 0;
        char file_url[1024];
        if (json_get_int(json_line, "user_id", &user_id) < 0 ||
            json_get_int(json_line, "assignment_id", &assignment_id) < 0 ||
            json_get_str(json_line, "file_url", file_url, sizeof file_url) < 0) {
            respond_err(response, response_cap, "user_id, assignment_id, file_url required");
            return;
        }
        if (db_submit_assignment(user_id, assignment_id, file_url) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        respond_ok(response, response_cap, NULL);
        return;
    }

    if (strcmp(action, "get_quiz") == 0) {
        int quiz_id = 0;
        if (json_get_int(json_line, "quiz_id", &quiz_id) < 0) {
            respond_err(response, response_cap, "quiz_id required");
            return;
        }
        static char quiz_json[524288];
        if (db_get_quiz(quiz_id, quiz_json, sizeof quiz_json) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,%s", quiz_json + 1);
        return;
    }

    if (strcmp(action, "submit_quiz") == 0) {
        int user_id = 0, quiz_id = 0;
        if (json_get_int(json_line, "user_id", &user_id) < 0 ||
            json_get_int(json_line, "quiz_id", &quiz_id) < 0) {
            respond_err(response, response_cap, "user_id and quiz_id required");
            return;
        }
        int q_ids[JSON_MAX_PAIRS], a_ids[JSON_MAX_PAIRS], n = 0;
        if (json_get_int_pairs(json_line, "question_ids", "answer_ids", q_ids, a_ids, &n) < 0) {
            respond_err(response, response_cap, "question_ids and answer_ids arrays required (same length)");
            return;
        }
        int correct = 0, total = 0;
        if (db_submit_quiz(user_id, quiz_id, q_ids, a_ids, n, &correct, &total) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        char extra[128];
        snprintf(extra, sizeof extra, "\"correct\":%d,\"total\":%d", correct, total);
        respond_ok(response, response_cap, extra);
        return;
    }

    respond_err(response, response_cap, "unknown action");
}

/* ===== server ===== */

/* Handles one client connection synchronously: reads request, replies, closes. */
static void serve_client(socket_t cfd) {
    unsigned char *buf = (unsigned char *)malloc(MAX_LINE + 1);
    if (!buf) {
        CLOSESOCK(cfd);
        return;
    }

    size_t pos = 0;
    while (pos < MAX_LINE) {
        char ch;
        ssize_t n;
#ifdef _WIN32
        n = recv(cfd, &ch, 1, 0);
#else
        n = read(cfd, &ch, 1);
#endif
        if (n <= 0)
            break;
        if (ch == '\n' || ch == '\r') {
            if (ch == '\r') {
#ifdef _WIN32
                recv(cfd, &ch, 1, 0);
#else
                read(cfd, &ch, 1);
#endif
            }
            break;
        }
        buf[pos++] = (unsigned char)ch;
    }
    buf[pos] = '\0';

    char response[MAX_LINE + 64];
    if (pos > 0) {
        fprintf(stderr, "REQ: %s\n", (char *)buf);
        fflush(stderr);
        handle_request((char *)buf, response, sizeof response);
        fprintf(stderr, "RESP: %s\n", response);
        fflush(stderr);
    } else {
        snprintf(response, sizeof response, "{\"ok\":false,\"error\":\"empty request\"}");
        fprintf(stderr, "REQ: <empty>\n");
        fprintf(stderr, "RESP: %s\n", response);
        fflush(stderr);
    }

    size_t rlen = strlen(response);
    if (rlen + 1 < sizeof response) {
        response[rlen] = '\n';
        response[rlen + 1] = '\0';
        rlen++;
    }
#ifdef _WIN32
    send(cfd, response, (int)rlen, 0);
#else
    (void)write(cfd, response, rlen);
#endif

    free(buf);
    CLOSESOCK(cfd);
}

static volatile sig_atomic_t stop_flag = 0;

/* Handles Ctrl+C by signaling server loop to stop. */
static void on_sigint(int sig) {
    (void)sig;
    stop_flag = 1;
}

/* Starts TCP server, accepts clients and serves them synchronously. */
int main(int argc, char **argv) {
    int port = DEFAULT_PORT;
    const char *conninfo = getenv("LMS_PGCONN");
    if (!conninfo || !*conninfo)
        conninfo = "host=pvot-cluster.tstu.tver.ru port=5432 dbname=lms user=mpi";

    if (argc >= 2)
        port = atoi(argv[1]);
    if (argc >= 3)
        conninfo = argv[2];

    winsock_once();

    if (db_init(conninfo) < 0) {
        fprintf(stderr, "db_init failed: %s\n", db_last_error());
        return 1;
    }

    signal(SIGINT, on_sigint);
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif

    socket_t srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv == INVALID_SOCKET) {
        fprintf(stderr, "socket: %d\n", (int)SOCKERR);
        db_shutdown();
        return 1;
    }

    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);

    if (bind(srv, (struct sockaddr *)&addr, sizeof addr) == SOCKET_ERROR) {
        fprintf(stderr, "bind port %d failed: %d\n", port, (int)SOCKERR);
        CLOSESOCK(srv);
        db_shutdown();
        return 1;
    }
    if (listen(srv, 32) == SOCKET_ERROR) {
        fprintf(stderr, "listen failed\n");
        CLOSESOCK(srv);
        db_shutdown();
        return 1;
    }

    printf("LMS server listening on TCP %d (LMS_PGCONN or argv[2] for DB)\n", port);

    while (!stop_flag) {
        struct sockaddr_in cli;
        socklen_t clen = sizeof cli;
        socket_t cfd = accept(srv, (struct sockaddr *)&cli, &clen);
        if (cfd == INVALID_SOCKET) {
            if (stop_flag)
                break;
            continue;
        }
        {
            char ip[64];
            const char *p = inet_ntop(AF_INET, &cli.sin_addr, ip, sizeof ip);
            fprintf(stderr,
                    "ACCEPT: %s:%d\n",
                    p ? p : "?",
                    (int)ntohs(cli.sin_port));
            fflush(stderr);
        }
        serve_client(cfd);
    }

    CLOSESOCK(srv);
    db_shutdown();
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}
