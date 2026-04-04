#include "db.h"
#include "json_utils.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static PGconn *g_conn;
static char g_err[512];

/* Возвращает последнее сообщение об ошибке БД для API-слоя. */
const char *db_last_error(void) {
    return g_err[0] ? g_err : "unknown error";
}

/* Сохраняет текст ошибки в общий буфер. */
static void set_err(const char *msg) {
    snprintf(g_err, sizeof g_err, "%s", msg ? msg : "error");
}

/* Сохраняет ошибку libpq с контекстом операции. */
static void set_err_pq(const char *ctx) {
    const char *e = PQerrorMessage(g_conn);
    snprintf(g_err, sizeof g_err, "%s: %s", ctx, e ? e : "?");
}

/* Открывает подключение к PostgreSQL по conninfo. */
int db_init(const char *conninfo) {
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

/* Закрывает активное подключение к PostgreSQL. */
void db_shutdown(void) {
    if (g_conn) {
        PQfinish(g_conn);
        g_conn = NULL;
    }
}

/* Возвращает сырой указатель на PGconn (для возможного расширения). */
PGconn *db_conn(void) {
    return g_conn;
}

/* Регистрирует пользователя и создает пустой профиль, возвращает его user_id. */
int db_register_user(const char *name,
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
    PGresult *res =
        PQexecParams(g_conn, sql, 4, NULL, vals, lens, fmts, 0);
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

/* Проверяет логин/пароль и возвращает id, имя и роль пользователя. */
int db_login(const char *email,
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
    const char *nm = PQgetvalue(res, 0, 1);
    const char *rl = PQgetvalue(res, 0, 2);
    snprintf(out_name, name_cap, "%s", nm);
    snprintf(out_role, role_cap, "%s", rl);
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

/* Возвращает JSON-массив курсов с преподавателем. */
int db_list_courses(char *json_out, size_t cap) {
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
    json_out[0] = '\0';
    if (len + 2 >= cap) {
        PQclear(res);
        return -1;
    }
    json_out[len++] = '[';
    json_out[len] = '\0';
    int rows = PQntuples(res);
    for (int i = 0; i < rows; i++) {
        char piece[8192];
        const char *id = PQgetvalue(res, i, 0);
        const char *title = PQgetvalue(res, i, 1);
        const char *desc = PQgetvalue(res, i, 2);
        const char *teacher = PQgetvalue(res, i, 3);
        char jt[2048], jd[4096], jtr[512];
        json_escape_string(title, jt, sizeof jt);
        json_escape_string(desc, jd, sizeof jd);
        json_escape_string(teacher, jtr, sizeof jtr);
        snprintf(piece,
                 sizeof piece,
                 "%s{\"id\":%s,\"title\":%s,\"description\":%s,\"teacher\":%s}",
                 (i > 0 ? "," : ""),
                 id,
                 jt,
                 jd,
                 jtr);
        if (len + strlen(piece) + 2 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(json_out + len, piece, strlen(piece));
        len += strlen(piece);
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

/* Возвращает JSON-массив курсов конкретного преподавателя. */
int db_list_teacher_courses(int teacher_id, char *json_out, size_t cap) {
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
    size_t len = 0;
    json_out[0] = '\0';
    if (cap < 4) {
        PQclear(res);
        return -1;
    }
    json_out[len++] = '[';
    json_out[len] = '\0';
    int rows = PQntuples(res);
    for (int i = 0; i < rows; i++) {
        char piece[8192];
        const char *id = PQgetvalue(res, i, 0);
        const char *title = PQgetvalue(res, i, 1);
        const char *desc = PQgetvalue(res, i, 2);
        const char *teacher = PQgetvalue(res, i, 3);
        char jt[2048], jd[4096], jtr[512];
        json_escape_string(title, jt, sizeof jt);
        json_escape_string(desc, jd, sizeof jd);
        json_escape_string(teacher, jtr, sizeof jtr);
        snprintf(piece,
                 sizeof piece,
                 "%s{\"id\":%s,\"title\":%s,\"description\":%s,\"teacher\":%s}",
                 (i > 0 ? "," : ""),
                 id,
                 jt,
                 jd,
                 jtr);
        if (len + strlen(piece) + 2 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(json_out + len, piece, strlen(piece));
        len += strlen(piece);
        json_out[len] = '\0';
    }
    json_out[len++] = ']';
    json_out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

/* Добавляет курс, если user_id — teacher или admin. */
int db_create_course(int user_id, const char *title, const char *description, int *out_course_id) {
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

/* Обновляет название и описание курса только для владельца (teacher_id). */
int db_update_course(int user_id, int course_id, const char *title, const char *description) {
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

/* Записывает пользователя на курс (повторная запись игнорируется). */
int db_enroll(int user_id, int course_id) {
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

/* Возвращает JSON-массив уроков указанного курса. */
int db_list_lessons(int course_id, char *json_out, size_t cap) {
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
    json_out[0] = '\0';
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
        if (len + strlen(piece) + 2 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(json_out + len, piece, strlen(piece));
        len += strlen(piece);
        json_out[len] = '\0';
    }
    json_out[len++] = ']';
    json_out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

/* Возвращает JSON-массив заданий по курсу. */
int db_list_assignments(int course_id, char *json_out, size_t cap) {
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
        if (len + strlen(piece) + 2 >= cap) {
            PQclear(res);
            return -1;
        }
        memcpy(json_out + len, piece, strlen(piece));
        len += strlen(piece);
        json_out[len] = '\0';
    }
    json_out[len++] = ']';
    json_out[len] = '\0';
    PQclear(res);
    g_err[0] = '\0';
    return 0;
}

/* Создает или обновляет отправку задания от пользователя. */
int db_submit_assignment(int user_id, int assignment_id, const char *file_url) {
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

/* Возвращает тест с вопросами и вариантами ответов (без флагов правильности). */
int db_get_quiz(int quiz_id, char *json_out, size_t cap) {
    if (!g_conn)
        return -1;
    char qid[32];
    snprintf(qid, sizeof qid, "%d", quiz_id);
    const char *sql_quiz =
        "SELECT id, title, course_id FROM quizzes WHERE id = $1::int";
    const char *qv[1] = {qid};
    int ql[1] = {(int)strlen(qid)};
    int qf[1] = {0};
    PGresult *rq = PQexecParams(g_conn, sql_quiz, 1, NULL, qv, ql, qf, 0);
    if (PQresultStatus(rq) != PGRES_TUPLES_OK || PQntuples(rq) < 1) {
        set_err("quiz not found");
        PQclear(rq);
        return -1;
    }
    const char *sql_q =
        "SELECT id, text FROM questions WHERE quiz_id = $1::int ORDER BY id";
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
        if (len + strlen(head) >= cap) {
            PQclear(questions);
            return -1;
        }
        memcpy(json_out + len, head, strlen(head));
        len += strlen(head);
        json_out[len] = '\0';

        char pqid[32];
        snprintf(pqid, sizeof pqid, "%s", PQgetvalue(questions, i, 0));
        const char *sql_a =
            "SELECT id, text FROM answers WHERE question_id = $1::int ORDER BY id";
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
            if (len + strlen(ap) + 4 >= cap) {
                PQclear(ans);
                PQclear(questions);
                return -1;
            }
            memcpy(json_out + len, ap, strlen(ap));
            len += strlen(ap);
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

/* Сохраняет ответы пользователя на тест и вычисляет correct/total. */
int db_submit_quiz(int user_id,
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

    const char *ans_ok =
        "SELECT COUNT(*) FROM answers WHERE id = $2::int AND question_id = $1::int";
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

    const char *sql_tot =
        "SELECT COUNT(*) FROM questions WHERE quiz_id = $1::int";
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
