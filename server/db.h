#ifndef DB_H
#define DB_H

#include <libpq-fe.h>

int db_init(const char *conninfo);
void db_shutdown(void);
PGconn *db_conn(void);
const char *db_last_error(void);

int db_register_user(const char *name,
                     const char *email,
                     const char *password,
                     const char *role_name,
                     int *out_user_id);

int db_login(const char *email,
             const char *password,
             int *out_user_id,
             char *out_name,
             size_t name_cap,
             char *out_role,
             size_t role_cap);

int db_list_courses(char *json_out, size_t cap);

/* Курсы, где пользователь указан как teacher_id (для кабинета преподавателя). */
int db_list_teacher_courses(int teacher_id, char *json_out, size_t cap);

/* Создать курс (только роль teacher или admin; teacher_id = user_id). */
int db_create_course(int user_id, const char *title, const char *description, int *out_course_id);

/* Обновить курс (только владелец курса по teacher_id). */
int db_update_course(int user_id, int course_id, const char *title, const char *description);

int db_enroll(int user_id, int course_id);

int db_list_lessons(int course_id, char *json_out, size_t cap);

int db_list_assignments(int course_id, char *json_out, size_t cap);

int db_submit_assignment(int user_id, int assignment_id, const char *file_url);

int db_get_quiz(int quiz_id, char *json_out, size_t cap);

int db_submit_quiz(int user_id,
                   int quiz_id,
                   const int *question_ids,
                   const int *answer_ids,
                   int n_pairs,
                   int *correct_out,
                   int *total_out);

#endif
