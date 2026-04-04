/*
 * Однофайловый TCP-сервер LMS: протокол JSON по строкам, PostgreSQL (libpq).
 * API совпадает с модульным сервером, включая:
 *   list_teacher_courses, create_course, update_course
 *
 * Сборка (Linux):
 *   gcc -O2 -Wall lms_server_single.c -o lms_server_single -lpq
 * Windows MinGW:
 *   gcc -O2 lms_server_single.c -o lms_server_single.exe -lpq -lws2_32
 *
 * Запуск: LMS_PGCONN="..." ./lms_server_single [порт] [conninfo]
 *
 * Остановка (Linux/macOS, процесс в foreground):
 *   Ctrl+C в том же терминале — корректное закрытие сокета и libpq.
 *   Из другого сеанса: kill -TERM <PID> (не -9, если можно).
 *   Порт освобождается; SO_REUSEADDR уже включён — повторный bind без долгого ожидания.
 * Если accept «молчит»: без SA_RESTART сигнал прерывает ожидание (см. setup_signals).
 */

#include <ctype.h>
#include <errno.h>
#if defined(__has_include)
#if __has_include(<libpq-fe.h>)
#include <libpq-fe.h>
#elif __has_include(<postgresql/libpq-fe.h>)
#include <postgresql/libpq-fe.h>
#else
#error "Не найден libpq-fe.h. Установите dev-пакет PostgreSQL (libpq) или укажите путь к заголовкам."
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
/*
 * winsock_once — один раз инициализирует сеть Windows (WSAStartup).
 * Зачем: без этого вызовы socket/send/recv на Windows не работают.
 */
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
/*
 * winsock_once — на Linux/macOS пустая заглушка (сокеты работают без WSAStartup).
 */
static void winsock_once(void) {}
#endif

#define MAX_LINE (256 * 1024)
#define DEFAULT_PORT 8765
#define JSON_MAX_PAIRS 64

/* ========== Разбор и сборка JSON (минимальный парсер для учебного протокола) ========== */

/*
 * json_escape_string — превращает строку C в литерал JSON (в кавычках, с экранированием).
 * Зачем: безопасно вставлять текст пользователя и ошибки в ответы сервера.
 */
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

/*
 * skip_ws — пропускает пробелы, табы и переводы строк при разборе JSON.
 * Зачем: клиент может слать JSON с произвольными пробелами.
 */
static const char *skip_ws(const char *p) {
    while (*p && isspace((unsigned char)*p))
        p++;
    return p;
}

/*
 * find_key — ищет ключ в «плоском» JSON-объекте и возвращает указатель на начало значения.
 * Зачем: вытаскивать поля action, email, user_id и т.д. без тяжёлой библиотеки.
 */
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

/*
 * json_get_str — читает строковое значение по ключу (в двойных кавычках).
 * Зачем: парсить name, email, password, title и другие текстовые поля запроса.
 */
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

/*
 * json_get_int — читает целое число по ключу (число или строка "123").
 * Зачем: user_id, course_id, quiz_id и т.п.
 */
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

/*
 * parse_int_array — разбирает массив целых в формате [1,2,3].
 * Зачем: внутренняя функция для submit_quiz (массивы id).
 */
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

/*
 * json_get_int_pairs — читает два параллельных массива question_ids и answer_ids одинаковой длины.
 * Зачем: действие submit_quiz передаёт ответы парами «вопрос → выбранный ответ».
 */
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

/* ========== Слой базы данных (PostgreSQL через libpq) ========== */
static PGconn *g_conn;
static char g_err[512];

/*
 * db_last_error — текст последней ошибки БД для ответа клиенту.
 * Зачем: единое место хранения сообщения после неудачного SQL.
 */
static const char *db_last_error(void) {
    return g_err[0] ? g_err : "unknown error";
}

/*
 * set_err — записывает произвольное сообщение об ошибке в g_err.
 * Зачем: бизнес-ошибки (неверный логин, нет прав), не из libpq.
 */
static void set_err(const char *msg) {
    snprintf(g_err, sizeof g_err, "%s", msg ? msg : "error");
}

/*
 * set_err_pq — сохраняет ошибку libpq с подписью операции (например PQconnectdb).
 * Зачем: при отладке видно, на каком шаге упало подключение или запрос.
 */
static void set_err_pq(const char *ctx) {
    const char *e = PQerrorMessage(g_conn);
    snprintf(g_err, sizeof g_err, "%s: %s", ctx, e ? e : "?");
}

/*
 * db_init — подключается к PostgreSQL по строке conninfo (как в psql).
 * Зачем: старт сервера; без соединения запросы к таблицам невозможны.
 */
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

/*
 * db_shutdown — закрывает соединение с БД при остановке сервера.
 * Зачем: корректно освободить ресурсы на стороне PostgreSQL.
 */
static void db_shutdown(void) {
    if (g_conn) {
        PQfinish(g_conn);
        g_conn = NULL;
    }
}

/*
 * db_register_user — регистрирует пользователя и создаёт пустую запись в profiles.
 * Зачем: API register; роль задаётся именем (student/teacher/admin) из таблицы roles.
 */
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

/*
 * db_login — проверяет email+password и возвращает id, имя и роль.
 * Зачем: API login; клиент показывает меню в зависимости от роли.
 */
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

/*
 * db_list_courses — все курсы с именем преподавателя в виде JSON-массива.
 * Зачем: API list_courses для каталога студента.
 */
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

/*
 * db_list_teacher_courses — курсы, где teacher_id равен переданному user_id.
 * Зачем: API list_teacher_courses — кабинет преподавателя «мои курсы».
 */
static int db_list_teacher_courses(int teacher_id, char *json_out, size_t cap) {
    if (!g_conn)
        return -1;
    char tid[32];
    snprintf(tid, sizeof tid, "%d", teacher_id);
    const char *sql =
        "SELECT c.id, c.title, c.description, u.name AS teacher "
        "FROM courses c JOIN users u ON u.id = c.teacher_id "
        "WHERE c.teacher_id = $1::int ORDER BY c.id";
    const char *vals[1] = {tid};
    int lens[1] = {(int)strlen(tid)};
    int fmts[1] = {0};
    PGresult *res = PQexecParams(g_conn, sql, 1, NULL, vals, lens, fmts, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    if (cap < 4) {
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
    json_out[len++] = ']';
    json_out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

/*
 * db_create_course — добавляет курс с teacher_id = user_id.
 * Зачем: API create_course; в SQL проверяется, что пользователь teacher или admin.
 */
static int db_create_course(int user_id, const char *title, const char *description, int *out_course_id) {
    if (!g_conn || !title || !description || !out_course_id)
        return -1;
    char uid[32];
    snprintf(uid, sizeof uid, "%d", user_id);
    const char *sql =
        "INSERT INTO courses (title, description, teacher_id) "
        "SELECT $1, $2, $3::int "
        "WHERE EXISTS (SELECT 1 FROM users u JOIN roles r ON r.id = u.role_id "
        "              WHERE u.id = $3::int AND (r.name = 'teacher' OR r.name = 'admin')) "
        "RETURNING id";
    const char *vals[3] = {title, description, uid};
    int lens[3] = {(int)strlen(title), (int)strlen(description), (int)strlen(uid)};
    int fmts[3] = {0, 0, 0};
    PGresult *res = PQexecParams(g_conn, sql, 3, NULL, vals, lens, fmts, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK || PQntuples(res) < 1) {
        set_err("only teacher/admin can create course or invalid user");
        PQclear(res);
        return -1;
    }
    *out_course_id = atoi(PQgetvalue(res, 0, 0));
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

/*
 * db_update_course — меняет название и описание курса только если user_id — его владелец.
 * Зачем: API update_course; чужие курсы менять нельзя.
 */
static int db_update_course(int user_id, int course_id, const char *title, const char *description) {
    if (!g_conn || !title || !description)
        return -1;
    char uid[32], cid[32];
    snprintf(uid, sizeof uid, "%d", user_id);
    snprintf(cid, sizeof cid, "%d", course_id);
    const char *sql =
        "UPDATE courses SET title = $1, description = $2 "
        "WHERE id = $3::int AND teacher_id = $4::int RETURNING id";
    const char *vals[4] = {title, description, cid, uid};
    int lens[4] = {(int)strlen(title), (int)strlen(description), (int)strlen(cid), (int)strlen(uid)};
    int fmts[4] = {0, 0, 0, 0};
    PGresult *res = PQexecParams(g_conn, sql, 4, NULL, vals, lens, fmts, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK || PQntuples(res) < 1) {
        set_err("course not found or not your course");
        PQclear(res);
        return -1;
    }
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

/*
 * db_enroll — записывает пользователя на курс (повтор — без ошибки, ON CONFLICT DO NOTHING).
 * Зачем: API enroll для студента.
 */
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

/*
 * db_list_lessons — уроки курса (через модули) в JSON.
 * Зачем: API list_lessons.
 */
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

/*
 * db_list_assignments — задания курса с дедлайном в JSON.
 * Зачем: API list_assignments.
 */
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

/*
 * db_submit_assignment — создаёт или обновляет сдачу работы (URL файла).
 * Зачем: API submit_assignment.
 */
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

/*
 * db_get_quiz — собирает JSON: данные теста, вопросы и варианты (без признака is_correct).
 * Зачем: API get_quiz — клиент показывает тест, не зная правильные ответы.
 */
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

/*
 * db_submit_quiz — сохраняет ответы в user_answers и считает correct/total по is_correct.
 * Зачем: API submit_quiz; перед записью проверяется, что вопрос к тесту и ответ к вопросу.
 */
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

/*
 * db_get_user_role — имя роли пользователя (student/teacher/admin).
 * Зачем: проверки прав для новых API (профиль, админка, оценки).
 */
static int db_get_user_role(int user_id, char *role_out, size_t role_cap) {
    if (!g_conn || !role_out || role_cap < 8)
        return -1;
    char uid[32];
    snprintf(uid, sizeof uid, "%d", user_id);
    const char *sql =
        "SELECT r.name FROM users u JOIN roles r ON r.id = u.role_id WHERE u.id = $1::int";
    const char *v[1] = {uid};
    int l[1] = {(int)strlen(uid)};
    int f[1] = {0};
    PGresult *res = PQexecParams(g_conn, sql, 1, NULL, v, l, f, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK || PQntuples(res) < 1) {
        set_err("user not found");
        PQclear(res);
        return -1;
    }
    snprintf(role_out, role_cap, "%s", PQgetvalue(res, 0, 0));
    PQclear(res);
    return 0;
}

static int role_is_admin(const char *r) { return r && strcmp(r, "admin") == 0; }
static int role_is_teacher_or_admin(const char *r) {
    return r && (strcmp(r, "teacher") == 0 || strcmp(r, "admin") == 0);
}

static int db_list_roles_json(char *out, size_t cap) {
    if (!g_conn)
        return -1;
    PGresult *res = PQexec(g_conn, "SELECT id, name FROM roles ORDER BY id");
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    size_t len = 0;
    out[len++] = '[';
    out[len] = '\0';
    int n = PQntuples(res);
    for (int i = 0; i < n; i++) {
        char piece[256];
        char jn[128];
        json_escape_string(PQgetvalue(res, i, 1), jn, sizeof jn);
        snprintf(piece, sizeof piece, "%s{\"id\":%s,\"name\":%s}", (i > 0 ? "," : ""), PQgetvalue(res, i, 0), jn);
        size_t pl = strlen(piece);
        if (len + pl + 4 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(out + len, piece, pl);
        len += pl;
        out[len] = '\0';
    }
    out[len++] = ']';
    out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

static int db_list_users_admin_json(char *out, size_t cap) {
    if (!g_conn)
        return -1;
    const char *sql =
        "SELECT u.id, u.name, u.email, r.name AS role FROM users u "
        "JOIN roles r ON r.id = u.role_id ORDER BY u.id";
    PGresult *res = PQexec(g_conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    size_t len = 0;
    out[len++] = '[';
    int rows = PQntuples(res);
    for (int i = 0; i < rows; i++) {
        char jn[512], je[512], jr[128];
        json_escape_string(PQgetvalue(res, i, 1), jn, sizeof jn);
        json_escape_string(PQgetvalue(res, i, 2), je, sizeof je);
        json_escape_string(PQgetvalue(res, i, 3), jr, sizeof jr);
        char piece[1200];
        snprintf(piece, sizeof piece,
                 "%s{\"id\":%s,\"name\":%s,\"email\":%s,\"role\":%s}",
                 (i > 0 ? "," : ""), PQgetvalue(res, i, 0), jn, je, jr);
        size_t pl = strlen(piece);
        if (len + pl + 4 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(out + len, piece, pl);
        len += pl;
    }
    out[len++] = ']';
    out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

static int db_get_profile_json(int profile_user_id, char *out, size_t cap) {
    if (!g_conn)
        return -1;
    char uid[32];
    snprintf(uid, sizeof uid, "%d", profile_user_id);
    const char *sql =
        "SELECT user_id, bio, COALESCE(to_char(birth_date, 'YYYY-MM-DD'), '') FROM profiles WHERE user_id = $1::int";
    const char *v[1] = {uid};
    int l[1] = {(int)strlen(uid)};
    int f[1] = {0};
    PGresult *res = PQexecParams(g_conn, sql, 1, NULL, v, l, f, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK || PQntuples(res) < 1) {
        set_err("profile not found");
        PQclear(res);
        return -1;
    }
    char jb[8192], jd[16];
    json_escape_string(PQgetvalue(res, 0, 1), jb, sizeof jb);
    json_escape_string(PQgetvalue(res, 0, 2), jd, sizeof jd);
    snprintf(out, cap, "{\"user_id\":%s,\"bio\":%s,\"birth_date\":%s}", PQgetvalue(res, 0, 0), jb, jd);
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

static int db_update_profile(int profile_user_id, const char *bio, const char *birth_date_opt) {
    if (!g_conn || !bio)
        return -1;
    char uid[32];
    snprintf(uid, sizeof uid, "%d", profile_user_id);
    const char *bd = birth_date_opt && birth_date_opt[0] ? birth_date_opt : NULL;
    const char *sql =
        "UPDATE profiles SET bio = $2, birth_date = CASE WHEN $3::text IS NULL OR $3::text = '' THEN birth_date "
        "ELSE $3::date END WHERE user_id = $1::int";
    const char *vals[3] = {uid, bio, bd ? bd : ""};
    int lens[3] = {(int)strlen(uid), (int)strlen(bio), bd ? (int)strlen(bd) : 0};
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

static int db_list_categories_json(char *out, size_t cap) {
    if (!g_conn)
        return -1;
    PGresult *res = PQexec(g_conn, "SELECT id, name FROM categories ORDER BY id");
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    size_t len = 0;
    out[len++] = '[';
    int n = PQntuples(res);
    for (int i = 0; i < n; i++) {
        char jn[512];
        json_escape_string(PQgetvalue(res, i, 1), jn, sizeof jn);
        char piece[640];
        snprintf(piece, sizeof piece, "%s{\"id\":%s,\"name\":%s}", (i > 0 ? "," : ""), PQgetvalue(res, i, 0), jn);
        size_t pl = strlen(piece);
        if (len + pl + 4 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(out + len, piece, pl);
        len += pl;
    }
    out[len++] = ']';
    out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

static int db_list_course_categories_json(char *out, size_t cap) {
    if (!g_conn)
        return -1;
    const char *sql =
        "SELECT cc.course_id, cc.category_id, cat.name AS category_name, c.title AS course_title "
        "FROM course_categories cc "
        "JOIN categories cat ON cat.id = cc.category_id "
        "JOIN courses c ON c.id = cc.course_id ORDER BY cc.course_id, cc.category_id";
    PGresult *res = PQexec(g_conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    size_t len = 0;
    out[len++] = '[';
    int rows = PQntuples(res);
    for (int i = 0; i < rows; i++) {
        char jc[512], jn[512];
        json_escape_string(PQgetvalue(res, i, 2), jc, sizeof jc);
        json_escape_string(PQgetvalue(res, i, 3), jn, sizeof jn);
        char piece[1200];
        snprintf(piece, sizeof piece,
                 "%s{\"course_id\":%s,\"category_id\":%s,\"category_name\":%s,\"course_title\":%s}",
                 (i > 0 ? "," : ""), PQgetvalue(res, i, 0), PQgetvalue(res, i, 1), jc, jn);
        size_t pl = strlen(piece);
        if (len + pl + 4 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(out + len, piece, pl);
        len += pl;
    }
    out[len++] = ']';
    out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

static int db_list_enrollments_user_json(int user_id, char *out, size_t cap) {
    if (!g_conn)
        return -1;
    char uid[32];
    snprintf(uid, sizeof uid, "%d", user_id);
    const char *sql =
        "SELECT e.id, e.user_id, e.course_id, to_char(e.enrolled_at AT TIME ZONE 'UTC', "
        "'YYYY-MM-DD\"T\"HH24:MI:SSZ'), c.title FROM enrollments e "
        "JOIN courses c ON c.id = e.course_id WHERE e.user_id = $1::int ORDER BY e.id";
    const char *v[1] = {uid};
    int l[1] = {(int)strlen(uid)};
    int f[1] = {0};
    PGresult *res = PQexecParams(g_conn, sql, 1, NULL, v, l, f, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    size_t len = 0;
    out[len++] = '[';
    int rows = PQntuples(res);
    for (int i = 0; i < rows; i++) {
        char jt[1024];
        json_escape_string(PQgetvalue(res, i, 4), jt, sizeof jt);
        char piece[1400];
        snprintf(piece, sizeof piece,
                 "%s{\"id\":%s,\"user_id\":%s,\"course_id\":%s,\"enrolled_at\":\"%s\",\"course_title\":%s}",
                 (i > 0 ? "," : ""), PQgetvalue(res, i, 0), PQgetvalue(res, i, 1), PQgetvalue(res, i, 2),
                 PQgetvalue(res, i, 3), jt);
        size_t pl = strlen(piece);
        if (len + pl + 4 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(out + len, piece, pl);
        len += pl;
    }
    out[len++] = ']';
    out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

static int db_list_enrollments_course_json(int course_id, char *out, size_t cap) {
    if (!g_conn)
        return -1;
    char cid[32];
    snprintf(cid, sizeof cid, "%d", course_id);
    const char *sql =
        "SELECT e.id, e.user_id, e.course_id, to_char(e.enrolled_at AT TIME ZONE 'UTC', "
        "'YYYY-MM-DD\"T\"HH24:MI:SSZ'), u.name, u.email FROM enrollments e "
        "JOIN users u ON u.id = e.user_id WHERE e.course_id = $1::int ORDER BY e.id";
    const char *v[1] = {cid};
    int l[1] = {(int)strlen(cid)};
    int f[1] = {0};
    PGresult *res = PQexecParams(g_conn, sql, 1, NULL, v, l, f, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    size_t len = 0;
    out[len++] = '[';
    int rows = PQntuples(res);
    for (int i = 0; i < rows; i++) {
        char jn[512], je[512];
        json_escape_string(PQgetvalue(res, i, 4), jn, sizeof jn);
        json_escape_string(PQgetvalue(res, i, 5), je, sizeof je);
        char piece[1600];
        snprintf(piece, sizeof piece,
                 "%s{\"id\":%s,\"user_id\":%s,\"course_id\":%s,\"enrolled_at\":\"%s\",\"student_name\":%s,\"student_email\":%s}",
                 (i > 0 ? "," : ""), PQgetvalue(res, i, 0), PQgetvalue(res, i, 1), PQgetvalue(res, i, 2),
                 PQgetvalue(res, i, 3), jn, je);
        size_t pl = strlen(piece);
        if (len + pl + 4 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(out + len, piece, pl);
        len += pl;
    }
    out[len++] = ']';
    out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

static int db_teacher_or_admin_owns_course(int user_id, int course_id) {
    char role[64];
    if (db_get_user_role(user_id, role, sizeof role) < 0)
        return 0;
    if (role_is_admin(role))
        return 1;
    if (strcmp(role, "teacher") != 0)
        return 0;
    char uid[32], cid[32];
    snprintf(uid, sizeof uid, "%d", user_id);
    snprintf(cid, sizeof cid, "%d", course_id);
    const char *sql = "SELECT 1 FROM courses WHERE id = $2::int AND teacher_id = $1::int";
    const char *v[2] = {uid, cid};
    int l[2] = {(int)strlen(uid), (int)strlen(cid)};
    int f[2] = {0, 0};
    PGresult *res = PQexecParams(g_conn, sql, 2, NULL, v, l, f, 0);
    int ok = (PQresultStatus(res) == PGRES_TUPLES_OK && PQntuples(res) >= 1);
    PQclear(res);
    return ok;
}

static int db_list_modules_json(int course_id, char *out, size_t cap) {
    if (!g_conn)
        return -1;
    char cid[32];
    snprintf(cid, sizeof cid, "%d", course_id);
    const char *sql = "SELECT id, course_id, title FROM modules WHERE course_id = $1::int ORDER BY id";
    const char *v[1] = {cid};
    int l[1] = {(int)strlen(cid)};
    int f[1] = {0};
    PGresult *res = PQexecParams(g_conn, sql, 1, NULL, v, l, f, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    size_t len = 0;
    out[len++] = '[';
    int rows = PQntuples(res);
    for (int i = 0; i < rows; i++) {
        char jt[1024];
        json_escape_string(PQgetvalue(res, i, 2), jt, sizeof jt);
        char piece[1200];
        snprintf(piece, sizeof piece, "%s{\"id\":%s,\"course_id\":%s,\"title\":%s}", (i > 0 ? "," : ""),
                 PQgetvalue(res, i, 0), PQgetvalue(res, i, 1), jt);
        size_t pl = strlen(piece);
        if (len + pl + 4 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(out + len, piece, pl);
        len += pl;
    }
    out[len++] = ']';
    out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

static int db_list_materials_json(int lesson_id, char *out, size_t cap) {
    if (!g_conn)
        return -1;
    char lid[32];
    snprintf(lid, sizeof lid, "%d", lesson_id);
    const char *sql = "SELECT id, lesson_id, type, url FROM materials WHERE lesson_id = $1::int ORDER BY id";
    const char *v[1] = {lid};
    int l[1] = {(int)strlen(lid)};
    int f[1] = {0};
    PGresult *res = PQexecParams(g_conn, sql, 1, NULL, v, l, f, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    size_t len = 0;
    out[len++] = '[';
    int rows = PQntuples(res);
    for (int i = 0; i < rows; i++) {
        char jt[128], ju[2048];
        json_escape_string(PQgetvalue(res, i, 2), jt, sizeof jt);
        json_escape_string(PQgetvalue(res, i, 3), ju, sizeof ju);
        char piece[2400];
        snprintf(piece, sizeof piece, "%s{\"id\":%s,\"lesson_id\":%s,\"type\":%s,\"url\":%s}", (i > 0 ? "," : ""),
                 PQgetvalue(res, i, 0), PQgetvalue(res, i, 1), jt, ju);
        size_t pl = strlen(piece);
        if (len + pl + 4 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(out + len, piece, pl);
        len += pl;
    }
    out[len++] = ']';
    out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

static int db_list_progress_user_json(int user_id, char *out, size_t cap) {
    if (!g_conn)
        return -1;
    char uid[32];
    snprintf(uid, sizeof uid, "%d", user_id);
    const char *sql =
        "SELECT p.id, p.user_id, p.lesson_id, p.status, p.completion_percent::text, l.title FROM progress p "
        "JOIN lessons l ON l.id = p.lesson_id WHERE p.user_id = $1::int ORDER BY p.id";
    const char *v[1] = {uid};
    int l[1] = {(int)strlen(uid)};
    int f[1] = {0};
    PGresult *res = PQexecParams(g_conn, sql, 1, NULL, v, l, f, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    size_t len = 0;
    out[len++] = '[';
    int rows = PQntuples(res);
    for (int i = 0; i < rows; i++) {
        char jtitle[1024], jstatus[256];
        json_escape_string(PQgetvalue(res, i, 5), jtitle, sizeof jtitle);
        json_escape_string(PQgetvalue(res, i, 3), jstatus, sizeof jstatus);
        char piece[1600];
        snprintf(piece, sizeof piece,
                 "%s{\"id\":%s,\"user_id\":%s,\"lesson_id\":%s,\"status\":%s,\"completion_percent\":%s,\"lesson_title\":%s}",
                 (i > 0 ? "," : ""), PQgetvalue(res, i, 0), PQgetvalue(res, i, 1), PQgetvalue(res, i, 2),
                 jstatus, PQgetvalue(res, i, 4), jtitle);
        size_t pl = strlen(piece);
        if (len + pl + 4 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(out + len, piece, pl);
        len += pl;
    }
    out[len++] = ']';
    out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

static int db_list_certificates_user_json(int user_id, char *out, size_t cap) {
    if (!g_conn)
        return -1;
    char uid[32];
    snprintf(uid, sizeof uid, "%d", user_id);
    const char *sql =
        "SELECT cert.id, cert.user_id, cert.course_id, to_char(cert.issued_at AT TIME ZONE 'UTC', "
        "'YYYY-MM-DD\"T\"HH24:MI:SSZ'), c.title FROM certificates cert "
        "JOIN courses c ON c.id = cert.course_id WHERE cert.user_id = $1::int ORDER BY cert.id";
    const char *v[1] = {uid};
    int l[1] = {(int)strlen(uid)};
    int f[1] = {0};
    PGresult *res = PQexecParams(g_conn, sql, 1, NULL, v, l, f, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    size_t len = 0;
    out[len++] = '[';
    int rows = PQntuples(res);
    for (int i = 0; i < rows; i++) {
        char jt[1024];
        json_escape_string(PQgetvalue(res, i, 4), jt, sizeof jt);
        char piece[1400];
        snprintf(piece, sizeof piece,
                 "%s{\"id\":%s,\"user_id\":%s,\"course_id\":%s,\"issued_at\":\"%s\",\"course_title\":%s}",
                 (i > 0 ? "," : ""), PQgetvalue(res, i, 0), PQgetvalue(res, i, 1), PQgetvalue(res, i, 2),
                 PQgetvalue(res, i, 3), jt);
        size_t pl = strlen(piece);
        if (len + pl + 4 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(out + len, piece, pl);
        len += pl;
    }
    out[len++] = ']';
    out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

static int db_list_quizzes_course_json(int course_id, char *out, size_t cap) {
    if (!g_conn)
        return -1;
    char cid[32];
    snprintf(cid, sizeof cid, "%d", course_id);
    const char *sql = "SELECT id, course_id, title FROM quizzes WHERE course_id = $1::int ORDER BY id";
    const char *v[1] = {cid};
    int l[1] = {(int)strlen(cid)};
    int f[1] = {0};
    PGresult *res = PQexecParams(g_conn, sql, 1, NULL, v, l, f, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    size_t len = 0;
    out[len++] = '[';
    int rows = PQntuples(res);
    for (int i = 0; i < rows; i++) {
        char jt[1024];
        json_escape_string(PQgetvalue(res, i, 2), jt, sizeof jt);
        char piece[1200];
        snprintf(piece, sizeof piece, "%s{\"id\":%s,\"course_id\":%s,\"title\":%s}", (i > 0 ? "," : ""),
                 PQgetvalue(res, i, 0), PQgetvalue(res, i, 1), jt);
        size_t pl = strlen(piece);
        if (len + pl + 4 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(out + len, piece, pl);
        len += pl;
    }
    out[len++] = ']';
    out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

static int db_assignment_course_id(int assignment_id) {
    char aid[32];
    snprintf(aid, sizeof aid, "%d", assignment_id);
    const char *sql = "SELECT course_id FROM assignments WHERE id = $1::int";
    const char *v[1] = {aid};
    int l[1] = {(int)strlen(aid)};
    int f[1] = {0};
    PGresult *res = PQexecParams(g_conn, sql, 1, NULL, v, l, f, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK || PQntuples(res) < 1) {
        PQclear(res);
        return -1;
    }
    int cid = atoi(PQgetvalue(res, 0, 0));
    PQclear(res);
    return cid;
}

static int db_list_submissions_assignment_json(int assignment_id, char *out, size_t cap) {
    if (!g_conn)
        return -1;
    char aid[32];
    snprintf(aid, sizeof aid, "%d", assignment_id);
    const char *sql =
        "SELECT s.id, s.assignment_id, s.user_id, s.file_url, to_char(s.submitted_at AT TIME ZONE 'UTC', "
        "'YYYY-MM-DD\"T\"HH24:MI:SSZ'), u.name, "
        "(SELECT g.score::text FROM grades g WHERE g.submission_id = s.id LIMIT 1) AS score "
        "FROM submissions s JOIN users u ON u.id = s.user_id WHERE s.assignment_id = $1::int ORDER BY s.id";
    const char *v[1] = {aid};
    int l[1] = {(int)strlen(aid)};
    int f[1] = {0};
    PGresult *res = PQexecParams(g_conn, sql, 1, NULL, v, l, f, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    size_t len = 0;
    out[len++] = '[';
    int rows = PQntuples(res);
    for (int i = 0; i < rows; i++) {
        char jf[2048], jn[512];
        json_escape_string(PQgetvalue(res, i, 3), jf, sizeof jf);
        json_escape_string(PQgetvalue(res, i, 5), jn, sizeof jn);
        const char *sc = PQgetvalue(res, i, 6);
        char jsc[64];
        if (sc && sc[0])
            snprintf(jsc, sizeof jsc, "%s", sc);
        else
            snprintf(jsc, sizeof jsc, "null");
        char piece[3200];
        snprintf(piece, sizeof piece,
                 "%s{\"id\":%s,\"assignment_id\":%s,\"user_id\":%s,\"file_url\":%s,\"submitted_at\":\"%s\","
                 "\"student_name\":%s,\"score\":%s}",
                 (i > 0 ? "," : ""), PQgetvalue(res, i, 0), PQgetvalue(res, i, 1), PQgetvalue(res, i, 2), jf,
                 PQgetvalue(res, i, 4), jn, jsc);
        size_t pl = strlen(piece);
        if (len + pl + 4 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(out + len, piece, pl);
        len += pl;
    }
    out[len++] = ']';
    out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

static int db_grade_submission(int teacher_user_id, int submission_id, const char *score_str, const char *feedback) {
    if (!g_conn || !score_str || !feedback)
        return -1;
    char sid[32];
    snprintf(sid, sizeof sid, "%d", submission_id);
    const char *sql =
        "SELECT a.course_id FROM submissions s JOIN assignments a ON a.id = s.assignment_id WHERE s.id = $1::int";
    const char *v[1] = {sid};
    int l[1] = {(int)strlen(sid)};
    int f[1] = {0};
    PGresult *res = PQexecParams(g_conn, sql, 1, NULL, v, l, f, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK || PQntuples(res) < 1) {
        set_err("submission not found");
        PQclear(res);
        return -1;
    }
    int course_id = atoi(PQgetvalue(res, 0, 0));
    PQclear(res);
    if (!db_teacher_or_admin_owns_course(teacher_user_id, course_id)) {
        set_err("forbidden: not your course");
        return -1;
    }
    const char *sql2 =
        "INSERT INTO grades (submission_id, score, feedback) VALUES ($1::int, $2::numeric, $3) "
        "ON CONFLICT (submission_id) DO UPDATE SET score = EXCLUDED.score, feedback = EXCLUDED.feedback";
    const char *vals[3] = {sid, score_str, feedback};
    int lens[3] = {(int)strlen(sid), (int)strlen(score_str), (int)strlen(feedback)};
    int fmts[3] = {0, 0, 0};
    PGresult *r2 = PQexecParams(g_conn, sql2, 3, NULL, vals, lens, fmts, 0);
    if (PQresultStatus(r2) != PGRES_COMMAND_OK) {
        set_err(PQresultErrorMessage(r2));
        PQclear(r2);
        return -1;
    }
    PQclear(r2);
    g_err[0] = '\0';
    return 0;
}

static int db_list_comments_lesson_json(int lesson_id, char *out, size_t cap) {
    if (!g_conn)
        return -1;
    char lid[32];
    snprintf(lid, sizeof lid, "%d", lesson_id);
    const char *sql =
        "SELECT c.id, c.user_id, c.lesson_id, c.text, to_char(c.created_at AT TIME ZONE 'UTC', "
        "'YYYY-MM-DD\"T\"HH24:MI:SSZ'), u.name FROM comments c "
        "JOIN users u ON u.id = c.user_id WHERE c.lesson_id = $1::int ORDER BY c.created_at";
    const char *v[1] = {lid};
    int l[1] = {(int)strlen(lid)};
    int f[1] = {0};
    PGresult *res = PQexecParams(g_conn, sql, 1, NULL, v, l, f, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    size_t len = 0;
    out[len++] = '[';
    int rows = PQntuples(res);
    for (int i = 0; i < rows; i++) {
        char jt[4096], jn[512];
        json_escape_string(PQgetvalue(res, i, 3), jt, sizeof jt);
        json_escape_string(PQgetvalue(res, i, 5), jn, sizeof jn);
        char piece[4800];
        snprintf(piece, sizeof piece,
                 "%s{\"id\":%s,\"user_id\":%s,\"lesson_id\":%s,\"text\":%s,\"created_at\":\"%s\",\"author_name\":%s}",
                 (i > 0 ? "," : ""), PQgetvalue(res, i, 0), PQgetvalue(res, i, 1), PQgetvalue(res, i, 2), jt,
                 PQgetvalue(res, i, 4), jn);
        size_t pl = strlen(piece);
        if (len + pl + 4 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(out + len, piece, pl);
        len += pl;
    }
    out[len++] = ']';
    out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

static int db_add_comment(int user_id, int lesson_id, const char *text) {
    if (!g_conn || !text)
        return -1;
    char u[32], l[32];
    snprintf(u, sizeof u, "%d", user_id);
    snprintf(l, sizeof l, "%d", lesson_id);
    const char *vals[3] = {u, l, text};
    int lens[3] = {(int)strlen(u), (int)strlen(l), (int)strlen(text)};
    int fmts[3] = {0, 0, 0};
    const char *sql = "INSERT INTO comments (user_id, lesson_id, text) VALUES ($1::int, $2::int, $3)";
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

static int db_issue_certificate(int admin_user_id, int student_user_id, int course_id) {
    char role[64];
    if (db_get_user_role(admin_user_id, role, sizeof role) < 0 || !role_is_admin(role)) {
        set_err("forbidden: admin only");
        return -1;
    }
    char u[32], c[32];
    snprintf(u, sizeof u, "%d", student_user_id);
    snprintf(c, sizeof c, "%d", course_id);
    const char *vals[2] = {u, c};
    int lens[2] = {(int)strlen(u), (int)strlen(c)};
    int fmts[2] = {0, 0};
    const char *sql =
        "INSERT INTO certificates (user_id, course_id) VALUES ($1::int, $2::int) ON CONFLICT DO NOTHING";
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

static int db_admin_table_counts_json(char *out, size_t cap) {
    if (!g_conn)
        return -1;
    const char *sql =
        "SELECT json_build_object("
        "'roles',(SELECT COUNT(*)::int FROM roles),"
        "'users',(SELECT COUNT(*)::int FROM users),"
        "'profiles',(SELECT COUNT(*)::int FROM profiles),"
        "'courses',(SELECT COUNT(*)::int FROM courses),"
        "'categories',(SELECT COUNT(*)::int FROM categories),"
        "'course_categories',(SELECT COUNT(*)::int FROM course_categories),"
        "'modules',(SELECT COUNT(*)::int FROM modules),"
        "'lessons',(SELECT COUNT(*)::int FROM lessons),"
        "'materials',(SELECT COUNT(*)::int FROM materials),"
        "'enrollments',(SELECT COUNT(*)::int FROM enrollments),"
        "'progress',(SELECT COUNT(*)::int FROM progress),"
        "'certificates',(SELECT COUNT(*)::int FROM certificates),"
        "'assignments',(SELECT COUNT(*)::int FROM assignments),"
        "'submissions',(SELECT COUNT(*)::int FROM submissions),"
        "'grades',(SELECT COUNT(*)::int FROM grades),"
        "'quizzes',(SELECT COUNT(*)::int FROM quizzes),"
        "'questions',(SELECT COUNT(*)::int FROM questions),"
        "'answers',(SELECT COUNT(*)::int FROM answers),"
        "'user_answers',(SELECT COUNT(*)::int FROM user_answers),"
        "'comments',(SELECT COUNT(*)::int FROM comments)"
        ")::text";
    PGresult *res = PQexec(g_conn, sql);
    if (PQresultStatus(res) != PGRES_TUPLES_OK || PQntuples(res) < 1) {
        set_err(PQresultErrorMessage(res));
        PQclear(res);
        return -1;
    }
    snprintf(out, cap, "%s", PQgetvalue(res, 0, 0));
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

/* ========== Обработка API: из JSON-запроса в JSON-ответ ========== */

/*
 * respond_ok — формирует успешный ответ {"ok":true} или с дополнительными полями после запятой.
 * Зачем: единый формат успеха для всех действий (register, login, enroll, …).
 */
static void respond_ok(char *buf, size_t cap, const char *extra_kv) {
    if (!extra_kv || !*extra_kv)
        snprintf(buf, cap, "{\"ok\":true}");
    else
        snprintf(buf, cap, "{\"ok\":true,%s}", extra_kv);
}

/*
 * respond_err — ответ {"ok":false,"error":"..."} с экранированием текста ошибки.
 * Зачем: клиент всегда может разобрать ошибку и не сломать JSON спецсимволами.
 */
static void respond_err(char *buf, size_t cap, const char *msg) {
    char esc[1024];
    if (json_escape_string(msg, esc, sizeof esc) < 0)
        snprintf(buf, cap, "{\"ok\":false,\"error\":\"internal\"}");
    else
        snprintf(buf, cap, "{\"ok\":false,\"error\":%s}", esc);
}

/*
 * handle_request — диспетчер: читает поле "action" и вызывает нужную логику + SQL.
 * Зачем: одна точка входа для всех команд LMS (регистрация, курсы, тесты, …).
 */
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
        /* Буфер extra увеличен, чтобы snprintf не обрезал длинные имя/роль в JSON. */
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

    if (strcmp(action, "list_teacher_courses") == 0) {
        int user_id = 0;
        if (json_get_int(json_line, "user_id", &user_id) < 0) {
            respond_err(response, response_cap, "user_id required");
            return;
        }
        static char tc_json[262144];
        if (db_list_teacher_courses(user_id, tc_json, sizeof tc_json) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"courses\":%s}", tc_json);
        return;
    }

    if (strcmp(action, "create_course") == 0) {
        int user_id = 0;
        char title[512], description[4096];
        if (json_get_int(json_line, "user_id", &user_id) < 0 ||
            json_get_str(json_line, "title", title, sizeof title) < 0 ||
            json_get_str(json_line, "description", description, sizeof description) < 0) {
            respond_err(response, response_cap, "user_id, title, description required");
            return;
        }
        int new_id = 0;
        if (db_create_course(user_id, title, description, &new_id) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        char extra[64];
        snprintf(extra, sizeof extra, "\"course_id\":%d", new_id);
        respond_ok(response, response_cap, extra);
        return;
    }

    if (strcmp(action, "update_course") == 0) {
        int user_id = 0, course_id = 0;
        char title[512], description[4096];
        if (json_get_int(json_line, "user_id", &user_id) < 0 ||
            json_get_int(json_line, "course_id", &course_id) < 0 ||
            json_get_str(json_line, "title", title, sizeof title) < 0 ||
            json_get_str(json_line, "description", description, sizeof description) < 0) {
            respond_err(response, response_cap, "user_id, course_id, title, description required");
            return;
        }
        if (db_update_course(user_id, course_id, title, description) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        respond_ok(response, response_cap, NULL);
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

    if (strcmp(action, "list_roles") == 0) {
        static char roles_b[8192];
        if (db_list_roles_json(roles_b, sizeof roles_b) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"roles\":%s}", roles_b);
        return;
    }

    if (strcmp(action, "list_users") == 0) {
        int admin_id = 0;
        if (json_get_int(json_line, "user_id", &admin_id) < 0) {
            respond_err(response, response_cap, "user_id required");
            return;
        }
        char rcheck[64];
        if (db_get_user_role(admin_id, rcheck, sizeof rcheck) < 0 || !role_is_admin(rcheck)) {
            respond_err(response, response_cap, "forbidden: admin only");
            return;
        }
        static char ub[262144];
        if (db_list_users_admin_json(ub, sizeof ub) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"users\":%s}", ub);
        return;
    }

    if (strcmp(action, "get_profile") == 0) {
        int for_uid = 0, req_uid = 0;
        if (json_get_int(json_line, "for_user_id", &for_uid) < 0 ||
            json_get_int(json_line, "user_id", &req_uid) < 0) {
            respond_err(response, response_cap, "for_user_id and user_id required");
            return;
        }
        char rr[64];
        if (db_get_user_role(req_uid, rr, sizeof rr) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        if (for_uid != req_uid && !role_is_admin(rr)) {
            respond_err(response, response_cap, "forbidden");
            return;
        }
        static char pb[16384];
        if (db_get_profile_json(for_uid, pb, sizeof pb) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"profile\":%s}", pb);
        return;
    }

    if (strcmp(action, "update_profile") == 0) {
        int for_uid = 0, req_uid = 0;
        char bio[8192], bdate[32] = "";
        if (json_get_int(json_line, "for_user_id", &for_uid) < 0 ||
            json_get_int(json_line, "user_id", &req_uid) < 0 ||
            json_get_str(json_line, "bio", bio, sizeof bio) < 0) {
            respond_err(response, response_cap, "for_user_id, user_id, bio required");
            return;
        }
        (void)json_get_str(json_line, "birth_date", bdate, sizeof bdate);
        char rr[64];
        if (db_get_user_role(req_uid, rr, sizeof rr) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        if (for_uid != req_uid && !role_is_admin(rr)) {
            respond_err(response, response_cap, "forbidden");
            return;
        }
        if (db_update_profile(for_uid, bio, bdate[0] ? bdate : NULL) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        respond_ok(response, response_cap, NULL);
        return;
    }

    if (strcmp(action, "list_categories") == 0) {
        static char cb[65536];
        if (db_list_categories_json(cb, sizeof cb) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"categories\":%s}", cb);
        return;
    }

    if (strcmp(action, "list_course_categories") == 0) {
        static char ccb[131072];
        if (db_list_course_categories_json(ccb, sizeof ccb) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"course_categories\":%s}", ccb);
        return;
    }

    if (strcmp(action, "list_my_enrollments") == 0) {
        int user_id = 0;
        if (json_get_int(json_line, "user_id", &user_id) < 0) {
            respond_err(response, response_cap, "user_id required");
            return;
        }
        static char eb[131072];
        if (db_list_enrollments_user_json(user_id, eb, sizeof eb) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"enrollments\":%s}", eb);
        return;
    }

    if (strcmp(action, "list_enrollments_for_course") == 0) {
        int course_id = 0, user_id = 0;
        if (json_get_int(json_line, "course_id", &course_id) < 0 ||
            json_get_int(json_line, "user_id", &user_id) < 0) {
            respond_err(response, response_cap, "course_id and user_id required");
            return;
        }
        if (!db_teacher_or_admin_owns_course(user_id, course_id)) {
            respond_err(response, response_cap, "forbidden: not your course");
            return;
        }
        static char eb2[131072];
        if (db_list_enrollments_course_json(course_id, eb2, sizeof eb2) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"enrollments\":%s}", eb2);
        return;
    }

    if (strcmp(action, "list_modules") == 0) {
        int course_id = 0;
        if (json_get_int(json_line, "course_id", &course_id) < 0) {
            respond_err(response, response_cap, "course_id required");
            return;
        }
        static char mb[65536];
        if (db_list_modules_json(course_id, mb, sizeof mb) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"modules\":%s}", mb);
        return;
    }

    if (strcmp(action, "list_materials") == 0) {
        int lesson_id = 0;
        if (json_get_int(json_line, "lesson_id", &lesson_id) < 0) {
            respond_err(response, response_cap, "lesson_id required");
            return;
        }
        static char mb2[131072];
        if (db_list_materials_json(lesson_id, mb2, sizeof mb2) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"materials\":%s}", mb2);
        return;
    }

    if (strcmp(action, "list_progress") == 0) {
        int for_uid = 0, req_uid = 0;
        if (json_get_int(json_line, "for_user_id", &for_uid) < 0 ||
            json_get_int(json_line, "user_id", &req_uid) < 0) {
            respond_err(response, response_cap, "for_user_id and user_id required");
            return;
        }
        char rr[64];
        if (db_get_user_role(req_uid, rr, sizeof rr) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        if (for_uid != req_uid && !role_is_admin(rr)) {
            respond_err(response, response_cap, "forbidden");
            return;
        }
        static char pb[262144];
        if (db_list_progress_user_json(for_uid, pb, sizeof pb) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"progress\":%s}", pb);
        return;
    }

    if (strcmp(action, "list_certificates") == 0) {
        int for_uid = 0, req_uid = 0;
        if (json_get_int(json_line, "for_user_id", &for_uid) < 0 ||
            json_get_int(json_line, "user_id", &req_uid) < 0) {
            respond_err(response, response_cap, "for_user_id and user_id required");
            return;
        }
        char rr[64];
        if (db_get_user_role(req_uid, rr, sizeof rr) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        if (for_uid != req_uid && !role_is_admin(rr)) {
            respond_err(response, response_cap, "forbidden");
            return;
        }
        static char cb2[65536];
        if (db_list_certificates_user_json(for_uid, cb2, sizeof cb2) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"certificates\":%s}", cb2);
        return;
    }

    if (strcmp(action, "list_quizzes_for_course") == 0) {
        int course_id = 0;
        if (json_get_int(json_line, "course_id", &course_id) < 0) {
            respond_err(response, response_cap, "course_id required");
            return;
        }
        static char qb[65536];
        if (db_list_quizzes_course_json(course_id, qb, sizeof qb) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"quizzes\":%s}", qb);
        return;
    }

    if (strcmp(action, "list_submissions") == 0) {
        int assignment_id = 0, user_id = 0;
        if (json_get_int(json_line, "assignment_id", &assignment_id) < 0 ||
            json_get_int(json_line, "user_id", &user_id) < 0) {
            respond_err(response, response_cap, "assignment_id and user_id required");
            return;
        }
        int cid = db_assignment_course_id(assignment_id);
        if (cid < 0) {
            respond_err(response, response_cap, "assignment not found");
            return;
        }
        if (!db_teacher_or_admin_owns_course(user_id, cid)) {
            respond_err(response, response_cap, "forbidden: not your course");
            return;
        }
        static char sb[262144];
        if (db_list_submissions_assignment_json(assignment_id, sb, sizeof sb) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"submissions\":%s}", sb);
        return;
    }

    if (strcmp(action, "grade_submission") == 0) {
        int user_id = 0, submission_id = 0;
        char score_s[32], feedback[4096];
        if (json_get_int(json_line, "user_id", &user_id) < 0 ||
            json_get_int(json_line, "submission_id", &submission_id) < 0 ||
            json_get_str(json_line, "score", score_s, sizeof score_s) < 0) {
            respond_err(response, response_cap, "user_id, submission_id, score required");
            return;
        }
        if (json_get_str(json_line, "feedback", feedback, sizeof feedback) < 0)
            feedback[0] = '\0';
        if (db_grade_submission(user_id, submission_id, score_s, feedback) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        respond_ok(response, response_cap, NULL);
        return;
    }

    if (strcmp(action, "list_comments") == 0) {
        int lesson_id = 0;
        if (json_get_int(json_line, "lesson_id", &lesson_id) < 0) {
            respond_err(response, response_cap, "lesson_id required");
            return;
        }
        static char cmb[262144];
        if (db_list_comments_lesson_json(lesson_id, cmb, sizeof cmb) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"comments\":%s}", cmb);
        return;
    }

    if (strcmp(action, "add_comment") == 0) {
        int user_id = 0, lesson_id = 0;
        char text[4096];
        if (json_get_int(json_line, "user_id", &user_id) < 0 ||
            json_get_int(json_line, "lesson_id", &lesson_id) < 0 ||
            json_get_str(json_line, "text", text, sizeof text) < 0) {
            respond_err(response, response_cap, "user_id, lesson_id, text required");
            return;
        }
        if (db_add_comment(user_id, lesson_id, text) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        respond_ok(response, response_cap, NULL);
        return;
    }

    if (strcmp(action, "issue_certificate") == 0) {
        int admin_id = 0, student_id = 0, course_id = 0;
        if (json_get_int(json_line, "user_id", &admin_id) < 0 ||
            json_get_int(json_line, "student_user_id", &student_id) < 0 ||
            json_get_int(json_line, "course_id", &course_id) < 0) {
            respond_err(response, response_cap, "user_id, student_user_id, course_id required");
            return;
        }
        if (db_issue_certificate(admin_id, student_id, course_id) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        respond_ok(response, response_cap, NULL);
        return;
    }

    if (strcmp(action, "admin_table_counts") == 0) {
        int admin_id = 0;
        if (json_get_int(json_line, "user_id", &admin_id) < 0) {
            respond_err(response, response_cap, "user_id required");
            return;
        }
        char rr[64];
        if (db_get_user_role(admin_id, rr, sizeof rr) < 0 || !role_is_admin(rr)) {
            respond_err(response, response_cap, "forbidden: admin only");
            return;
        }
        static char cnt[8192];
        if (db_admin_table_counts_json(cnt, sizeof cnt) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response, response_cap, "{\"ok\":true,\"table_counts\":%s}", cnt);
        return;
    }

    respond_err(response, response_cap, "unknown action");
}

/* ========== TCP-сервер (в однофайловой версии — клиенты по очереди) ========== */

/*
 * serve_client — читает одну строку JSON до \\n, вызывает handle_request, отправляет ответ, закрывает сокет.
 * Зачем: простой протокол «один запрос — один ответ» без потоков.
 */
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

/*
 * on_shutdown_signal — только выставляет флаг (async-signal-safe).
 * Зачем: выход из цикла accept + закрытие listen и PQfinish в main.
 */
static void on_shutdown_signal(int sig) {
    (void)sig;
    stop_flag = 1;
}

#ifndef _WIN32
/*
 * setup_signals — SIGINT/SIGTERM без SA_RESTART.
 * Зачем: по умолчанию signal()/SA_RESTART оставляют accept() блокирующимся после Ctrl+C
 * до следующего входящего TCP — кажется, что «порт занят» и процесс не умирает.
 */
static void setup_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_shutdown_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    (void)sigaction(SIGINT, &sa, NULL);
    (void)sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
}
#endif

/*
 * main — точка входа: читает порт и строку подключения к БД, слушает TCP, обрабатывает клиентов.
 * Зачем: запуск всего сервера из одного файла (аргументы или переменная LMS_PGCONN).
 */
int main(int argc, char **argv) {
    int port = DEFAULT_PORT;
    const char *conninfo = getenv("LMS_PGCONN");
    if (!conninfo || !*conninfo)
        conninfo = "host=povt-cluster.tstu.tver.ru port=5432 dbname=lms user=mpi";

    if (argc >= 2)
        port = atoi(argv[1]);
    if (argc >= 3)
        conninfo = argv[2];

    winsock_once();

    if (db_init(conninfo) < 0) {
        fprintf(stderr, "db_init failed: %s\n", db_last_error());
        return 1;
    }

#ifdef _WIN32
    signal(SIGINT, on_shutdown_signal);
#else
    setup_signals();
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
    fprintf(stderr, "Остановка: Ctrl+C здесь или kill -TERM <pid> этого процесса.\n");
    fflush(stderr);

    while (!stop_flag) {
        struct sockaddr_in cli;
        socklen_t clen = sizeof cli;
        socket_t cfd = accept(srv, (struct sockaddr *)&cli, &clen);
        if (cfd == INVALID_SOCKET) {
            if (stop_flag)
                break;
#ifndef _WIN32
            if (errno == EINTR)
                continue;
#endif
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

    fprintf(stderr, "LMS: останавливаюсь, закрываю порт %d и соединение с БД...\n", port);
    fflush(stderr);
    CLOSESOCK(srv);
    db_shutdown();
#ifdef _WIN32
    WSACleanup();
#endif
    fprintf(stderr, "LMS: выход завершён (порт свободен, новый запуск возможен сразу).\n");
    fflush(stderr);
    return 0;
}
