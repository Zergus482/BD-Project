-- LMS PostgreSQL schema: 20 tables, 3NF, indexes, seed data
-- Create DB: CREATE DATABASE lms; then \c lms and run this file

BEGIN;

DROP TABLE IF EXISTS user_answers CASCADE;
DROP TABLE IF EXISTS answers CASCADE;
DROP TABLE IF EXISTS questions CASCADE;
DROP TABLE IF EXISTS quizzes CASCADE;
DROP TABLE IF EXISTS grades CASCADE;
DROP TABLE IF EXISTS submissions CASCADE;
DROP TABLE IF EXISTS assignments CASCADE;
DROP TABLE IF EXISTS certificates CASCADE;
DROP TABLE IF EXISTS progress CASCADE;
DROP TABLE IF EXISTS enrollments CASCADE;
DROP TABLE IF EXISTS materials CASCADE;
DROP TABLE IF EXISTS comments CASCADE;
DROP TABLE IF EXISTS lessons CASCADE;
DROP TABLE IF EXISTS modules CASCADE;
DROP TABLE IF EXISTS course_categories CASCADE;
DROP TABLE IF EXISTS courses CASCADE;
DROP TABLE IF EXISTS categories CASCADE;
DROP TABLE IF EXISTS profiles CASCADE;
DROP TABLE IF EXISTS users CASCADE;
DROP TABLE IF EXISTS roles CASCADE;

CREATE TABLE roles (
    id         SERIAL PRIMARY KEY,
    name       VARCHAR(64) NOT NULL UNIQUE
);

CREATE TABLE users (
    id         SERIAL PRIMARY KEY,
    name       VARCHAR(255) NOT NULL,
    email      VARCHAR(255) NOT NULL UNIQUE,
    password   VARCHAR(255) NOT NULL,
    role_id    INTEGER NOT NULL REFERENCES roles(id) ON DELETE RESTRICT
);

CREATE TABLE profiles (
    id          SERIAL PRIMARY KEY,
    user_id     INTEGER NOT NULL UNIQUE REFERENCES users(id) ON DELETE CASCADE,
    bio         TEXT,
    birth_date  DATE
);

CREATE TABLE courses (
    id           SERIAL PRIMARY KEY,
    title        VARCHAR(512) NOT NULL,
    description  TEXT,
    teacher_id   INTEGER NOT NULL REFERENCES users(id) ON DELETE RESTRICT
);

CREATE TABLE categories (
    id    SERIAL PRIMARY KEY,
    name  VARCHAR(255) NOT NULL UNIQUE
);

CREATE TABLE course_categories (
    course_id    INTEGER NOT NULL REFERENCES courses(id) ON DELETE CASCADE,
    category_id  INTEGER NOT NULL REFERENCES categories(id) ON DELETE CASCADE,
    PRIMARY KEY (course_id, category_id)
);

CREATE TABLE modules (
    id         SERIAL PRIMARY KEY,
    course_id  INTEGER NOT NULL REFERENCES courses(id) ON DELETE CASCADE,
    title      VARCHAR(512) NOT NULL
);

CREATE TABLE lessons (
    id         SERIAL PRIMARY KEY,
    module_id  INTEGER NOT NULL REFERENCES modules(id) ON DELETE CASCADE,
    title      VARCHAR(512) NOT NULL,
    content    TEXT NOT NULL
);

CREATE TABLE materials (
    id         SERIAL PRIMARY KEY,
    lesson_id  INTEGER NOT NULL REFERENCES lessons(id) ON DELETE CASCADE,
    type       VARCHAR(64) NOT NULL,
    url        TEXT NOT NULL
);

CREATE TABLE enrollments (
    id           SERIAL PRIMARY KEY,
    user_id      INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    course_id    INTEGER NOT NULL REFERENCES courses(id) ON DELETE CASCADE,
    enrolled_at  TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    UNIQUE (user_id, course_id)
);

CREATE TABLE progress (
    id                  SERIAL PRIMARY KEY,
    user_id             INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    lesson_id           INTEGER NOT NULL REFERENCES lessons(id) ON DELETE CASCADE,
    status              VARCHAR(64) NOT NULL DEFAULT 'not_started',
    completion_percent  NUMERIC(5,2) NOT NULL DEFAULT 0 CHECK (completion_percent >= 0 AND completion_percent <= 100),
    UNIQUE (user_id, lesson_id)
);

CREATE TABLE certificates (
    id         SERIAL PRIMARY KEY,
    user_id    INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    course_id  INTEGER NOT NULL REFERENCES courses(id) ON DELETE CASCADE,
    issued_at  TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    UNIQUE (user_id, course_id)
);

CREATE TABLE assignments (
    id           SERIAL PRIMARY KEY,
    course_id    INTEGER NOT NULL REFERENCES courses(id) ON DELETE CASCADE,
    description  TEXT NOT NULL,
    deadline     TIMESTAMPTZ NOT NULL
);

CREATE TABLE submissions (
    id            SERIAL PRIMARY KEY,
    assignment_id INTEGER NOT NULL REFERENCES assignments(id) ON DELETE CASCADE,
    user_id       INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    file_url      TEXT NOT NULL,
    submitted_at  TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    UNIQUE (assignment_id, user_id)
);

CREATE TABLE grades (
    id             SERIAL PRIMARY KEY,
    submission_id  INTEGER NOT NULL UNIQUE REFERENCES submissions(id) ON DELETE CASCADE,
    score          NUMERIC(6,2) NOT NULL,
    feedback       TEXT
);

CREATE TABLE quizzes (
    id         SERIAL PRIMARY KEY,
    course_id  INTEGER NOT NULL REFERENCES courses(id) ON DELETE CASCADE,
    title      VARCHAR(512) NOT NULL
);

CREATE TABLE questions (
    id       SERIAL PRIMARY KEY,
    quiz_id  INTEGER NOT NULL REFERENCES quizzes(id) ON DELETE CASCADE,
    text     TEXT NOT NULL
);

CREATE TABLE answers (
    id          SERIAL PRIMARY KEY,
    question_id INTEGER NOT NULL REFERENCES questions(id) ON DELETE CASCADE,
    text        TEXT NOT NULL,
    is_correct  BOOLEAN NOT NULL DEFAULT FALSE
);

CREATE TABLE user_answers (
    id           SERIAL PRIMARY KEY,
    user_id      INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    question_id  INTEGER NOT NULL REFERENCES questions(id) ON DELETE CASCADE,
    answer_id    INTEGER NOT NULL REFERENCES answers(id) ON DELETE CASCADE,
    UNIQUE (user_id, question_id)
);

CREATE TABLE comments (
    id          SERIAL PRIMARY KEY,
    user_id     INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    lesson_id   INTEGER NOT NULL REFERENCES lessons(id) ON DELETE CASCADE,
    text        TEXT NOT NULL,
    created_at  TIMESTAMPTZ NOT NULL DEFAULT NOW()
);

-- Indexes for frequent lookups
CREATE INDEX idx_users_email ON users(email);
CREATE INDEX idx_users_role_id ON users(role_id);
CREATE INDEX idx_profiles_user_id ON profiles(user_id);
CREATE INDEX idx_courses_teacher_id ON courses(teacher_id);
CREATE INDEX idx_modules_course_id ON modules(course_id);
CREATE INDEX idx_lessons_module_id ON lessons(module_id);
CREATE INDEX idx_materials_lesson_id ON materials(lesson_id);
CREATE INDEX idx_enrollments_user_id ON enrollments(user_id);
CREATE INDEX idx_enrollments_course_id ON enrollments(course_id);
CREATE INDEX idx_progress_user_id ON progress(user_id);
CREATE INDEX idx_progress_lesson_id ON progress(lesson_id);
CREATE INDEX idx_certificates_user_id ON certificates(user_id);
CREATE INDEX idx_certificates_course_id ON certificates(course_id);
CREATE INDEX idx_assignments_course_id ON assignments(course_id);
CREATE INDEX idx_submissions_assignment_id ON submissions(assignment_id);
CREATE INDEX idx_submissions_user_id ON submissions(user_id);
CREATE INDEX idx_grades_submission_id ON grades(submission_id);
CREATE INDEX idx_quizzes_course_id ON quizzes(course_id);
CREATE INDEX idx_questions_quiz_id ON questions(quiz_id);
CREATE INDEX idx_answers_question_id ON answers(question_id);
CREATE INDEX idx_user_answers_user_id ON user_answers(user_id);
CREATE INDEX idx_user_answers_question_id ON user_answers(question_id);
CREATE INDEX idx_comments_lesson_id ON comments(lesson_id);
CREATE INDEX idx_comments_user_id ON comments(user_id);

-- Seed: roles
INSERT INTO roles (name) VALUES ('student'), ('teacher'), ('admin');

-- Users (passwords plain for demo only — use hashing in production)
INSERT INTO users (name, email, password, role_id) VALUES
  ('Alice Student', 'alice@lms.local', 'alice123', 1),
  ('Bob Teacher', 'bob@lms.local', 'bob123', 2),
  ('Carol Admin', 'carol@lms.local', 'carol123', 3);

INSERT INTO profiles (user_id, bio, birth_date) VALUES
  (1, 'CS student', '2002-05-10'),
  (2, 'Senior instructor', '1985-11-02'),
  (3, 'Platform admin', '1990-01-15');

INSERT INTO categories (name) VALUES
  ('Programming'),
  ('Databases'),
  ('Algorithms');

INSERT INTO courses (title, description, teacher_id) VALUES
  ('Introduction to C', 'Sockets and systems programming', 2),
  ('SQL and PostgreSQL', 'Relational design and queries', 2);

INSERT INTO course_categories (course_id, category_id) VALUES
  (1, 1),
  (2, 2);

INSERT INTO modules (course_id, title) VALUES
  (1, 'Week 1: Basics'),
  (1, 'Week 2: Networking'),
  (2, 'Module A: Modeling'),
  (2, 'Module B: Queries');

INSERT INTO lessons (module_id, title, content) VALUES
  (1, 'Hello World', 'Print and compile basics.'),
  (1, 'Pointers', 'Memory and pointers overview.'),
  (2, 'TCP echo', 'Build a minimal TCP server.'),
  (3, 'ER diagrams', 'Entities and relationships.'),
  (4, 'JOINs', 'Inner and outer joins.');

INSERT INTO materials (lesson_id, type, url) VALUES
  (1, 'pdf', 'https://example.com/c/hello.pdf'),
  (3, 'video', 'https://example.com/c/tcp-intro.mp4');

INSERT INTO enrollments (user_id, course_id, enrolled_at) VALUES
  (1, 1, NOW() - INTERVAL '2 days'),
  (1, 2, NOW() - INTERVAL '1 day');

INSERT INTO progress (user_id, lesson_id, status, completion_percent) VALUES
  (1, 1, 'completed', 100),
  (1, 2, 'in_progress', 40);

INSERT INTO assignments (course_id, description, deadline) VALUES
  (1, 'Implement a threaded TCP server skeleton.', NOW() + INTERVAL '7 days'),
  (2, 'Normalize a schema to 3NF.', NOW() + INTERVAL '14 days');

INSERT INTO submissions (assignment_id, user_id, file_url) VALUES
  (1, 1, 'https://files.example.com/u1/a1.zip');

INSERT INTO grades (submission_id, score, feedback) VALUES
  (1, 88.5, 'Good structure; add error handling.');

INSERT INTO quizzes (course_id, title) VALUES
  (1, 'C basics quiz'),
  (2, 'SQL quiz');

INSERT INTO questions (quiz_id, text) VALUES
  (1, 'What does TCP stand for?'),
  (1, 'Which header is needed for sockets on Windows?'),
  (2, 'Which keyword defines a primary key?');

INSERT INTO answers (question_id, text, is_correct) VALUES
  (1, 'Transmission Control Protocol', TRUE),
  (1, 'Total Copy Protocol', FALSE),
  (2, 'winsock2.h / WSAStartup', TRUE),
  (2, 'stdio.h only', FALSE),
  (3, 'PRIMARY KEY', TRUE),
  (3, 'MAIN KEY', FALSE);

INSERT INTO comments (user_id, lesson_id, text) VALUES
  (1, 3, 'Very helpful lesson on TCP!');

COMMIT;
