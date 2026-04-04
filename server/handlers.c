#include "handlers.h"
#include "db.h"
#include "json_utils.h"
#include <stdio.h>
#include <string.h>

/* Формирует успешный JSON-ответ и при необходимости добавляет дополнительные поля. */
static void respond_ok(char *buf, size_t cap, const char *extra_kv) {
    if (!extra_kv || !*extra_kv)
        snprintf(buf, cap, "{\"ok\":true}");
    else
        snprintf(buf, cap, "{\"ok\":true,%s}", extra_kv);
}

/* Формирует JSON-ошибку с безопасным экранированием текста сообщения. */
static void respond_err(char *buf, size_t cap, const char *msg) {
    char esc[1024];
    if (json_escape_string(msg, esc, sizeof esc) < 0)
        snprintf(buf, cap, "{\"ok\":false,\"error\":\"internal\"}");
    else
        snprintf(buf, cap, "{\"ok\":false,\"error\":%s}", esc);
}

/* Главный роутер API: разбирает action и вызывает соответствующую бизнес-логику. */
void handle_request(const char *json_line, char *response, size_t response_cap) {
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
        if (json_get_str(json_line, "role", role, sizeof role) < 0) {
            snprintf(role, sizeof role, "student");
        }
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
        char email[256], password[256];
        char uname[256], role[64];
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
        char jn[512], jr[256];
        json_escape_string(uname, jn, sizeof jn);
        json_escape_string(role, jr, sizeof jr);
        char extra[768];
        snprintf(extra,
                 sizeof extra,
                 "\"user_id\":%d,\"name\":%s,\"role\":%s",
                 uid,
                 jn,
                 jr);
        respond_ok(response, response_cap, extra);
        return;
    }

    if (strcmp(action, "list_courses") == 0) {
        static char courses_json[262144];
        if (db_list_courses(courses_json, sizeof courses_json) < 0) {
            respond_err(response, response_cap, db_last_error());
            return;
        }
        snprintf(response,
                 response_cap,
                 "{\"ok\":true,\"courses\":%s}",
                 courses_json);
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
        snprintf(response,
                 response_cap,
                 "{\"ok\":true,\"courses\":%s}",
                 tc_json);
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
        snprintf(response,
                 response_cap,
                 "{\"ok\":true,\"lessons\":%s}",
                 lessons_json);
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
            respond_err(response,
                        response_cap,
                        "user_id, assignment_id, file_url required");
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
        /* quiz_json: {"quiz":...,"questions":[...]} -> prepend ok */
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
        if (json_get_int_pairs(json_line,
                               "question_ids",
                               "answer_ids",
                               q_ids,
                               a_ids,
                               &n) < 0) {
            respond_err(response,
                        response_cap,
                        "question_ids and answer_ids arrays required (same length)");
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
