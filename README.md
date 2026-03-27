# LMS (Learning Management System)

Учебный проект: **PostgreSQL** + **TCP-сервер на C** (libpq, pthread, JSON построчно) + клиенты на **C#**: консольный и **WPF** (.NET 8, Windows).

## Структура проекта

| Путь | Назначение |
|------|------------|
| `database/schema.sql` | Схема из 20 таблиц, индексы, ограничения, тестовые данные |
| `server/db.c`, `db.h` | Подключение к PostgreSQL, параметризованные запросы |
| `server/json_utils.c`, `json_utils.h` | Экранирование и разбор простого JSON для запросов |
| `server/handlers.c`, `handlers.h` | Обработчики действий API |
| `server/server.c` | TCP-сервер, поток на соединение (`pthread`) |
| `server/Makefile` | Сборка `lms_server` |
| `client/LmsClient/` | Консольный клиент: меню, асинхронный TCP, `System.Text.Json` |
| `client/LmsClient.Wpf/` | **WPF**: вход/регистрация, курсы, уроки, задания, тесты, лог JSON |

Протокол: одна строка = один JSON-объект, ответ — одна строка JSON и символ перевода строки (`\n`).

---

## 1. Установка и база данных

1. Установите [PostgreSQL](https://www.postgresql.org/download/).
2. Создайте БД и примените схему:

```sql
CREATE DATABASE lms;
```

В командной строке:

```bash
psql -U postgres -f database/schema.sql
```

Либо из `psql`: `\c lms` затем `\i database/schema.sql` (укажите полный путь к файлу).

3. Пароли пользователей в `schema.sql` хранятся **в открытом виде** (только для демо). В продакшене используйте хеширование.

Тестовые учётные записи: `alice@lms.local` / `alice123`, `bob@lms.local` / `bob123`.

---

## 2. Сборка и запуск сервера (C)

Нужны **gcc**, **libpq** (заголовки и библиотека), **pthread** (в MinGW-w64 обычно есть).

**Linux** (пример):

```bash
sudo apt install build-essential libpq-dev
cd server
make
```

**Windows**: установите PostgreSQL, укажите путь к SDK:

```bash
cd server
make PGPREFIX="C:/Program Files/PostgreSQL/16"
```

Строка подключения по умолчанию в коде:  
`host=pvot-cluster.tstu.tver.ru port=5432 dbname=lms user=mpi`

Переопределение через переменную окружения **`LMS_PGCONN`** или второй аргумент командной строки:

```bash
export LMS_PGCONN="host=pvot-cluster.tstu.tver.ru port=5432 dbname=lms user=mpi password=ВАШ_ПАРОЛЬ"
./lms_server
```

Запуск:

```bash
./lms_server              # порт 8765
./lms_server 9000         # порт 9000
./lms_server 9000 "$LMS_PGCONN"
```

---

## 3. Запуск клиента (C#)

### Консоль

```bash
cd client/LmsClient
dotnet run -c Release
```

Укажите хост и порт при запуске. Сначала выполните вход (пункт меню 2).

### WPF (только Windows)

Требуется **.NET 8** и **Windows** (`net8.0-windows`).

**Visual Studio:** откройте корень репозитория через файл **`BD-Project.sln`** (или `client/LmsClient.Wpf/LmsClient.Wpf.csproj`). В установщике VS должна быть рабочая нагрузка **«Разработка классических приложений .NET»** (Desktop development with .NET). Если XAML не подсвечивается или проект выглядит как «библиотека», закройте папку и откройте именно **решение** `.sln`, а не режим «Открыть папку».

```bash
cd client/LmsClient.Wpf
dotnet run -c Release
```

Вверху окна задайте хост и порт сервера. Вкладки: **Курсы**, **Уроки**, **Задания**, **Тест**, **Ответ сервера** (подробный JSON). Запись на курс: выберите строку в таблице или введите ID в поле рядом с кнопкой «Записаться».

---

## 4. Действия API (`action`)

| `action` | Поля | Описание |
|----------|------|----------|
| `register` | `name`, `email`, `password`, опционально `role` (`student` / `teacher` / `admin`) | Регистрация |
| `login` | `email`, `password` | Вход |
| `list_courses` | — | Список курсов |
| `enroll` | `user_id`, `course_id` | Запись на курс |
| `list_lessons` | `course_id` | Уроки курса |
| `list_assignments` | `course_id` | Задания курса |
| `submit_assignment` | `user_id`, `assignment_id`, `file_url` | Отправка работы |
| `get_quiz` | `quiz_id` | Текст вопросов и варианты (без признака правильности) |
| `submit_quiz` | `user_id`, `quiz_id`, `question_ids`, `answer_ids` | Сохранение ответов и подсчёт верных |

Имена полей в JSON — в **`snake_case`**, как в таблицах.

---

## 5. Примеры запросов и ответов (JSON)

**Регистрация**

Запрос:

```json
{"action":"register","name":"Dan","email":"dan@lms.local","password":"secret","role":"student"}
```

Ответ:

```json
{"ok":true,"user_id":4}
```

**Вход**

Запрос:

```json
{"action":"login","email":"alice@lms.local","password":"alice123"}
```

Ответ:

```json
{"ok":true,"user_id":1,"name":"Alice Student","role":"student"}
```

**Список курсов**

Запрос:

```json
{"action":"list_courses"}
```

Ответ (фрагмент):

```json
{"ok":true,"courses":[{"id":1,"title":"Introduction to C","description":"Sockets and systems programming","teacher":"Bob Teacher"}]}
```

**Запись на курс**

Запрос:

```json
{"action":"enroll","user_id":1,"course_id":2}
```

Ответ:

```json
{"ok":true}
```

**Уроки**

Запрос:

```json
{"action":"list_lessons","course_id":1}
```

**Отправка задания**

Запрос:

```json
{"action":"submit_assignment","user_id":1,"assignment_id":1,"file_url":"https://files.example.com/homework.zip"}
```

**Тест: получить**

Запрос:

```json
{"action":"get_quiz","quiz_id":1}
```

**Тест: отправить ответы** (пары вопрос–ответ в двух массивах одинаковой длины)

Запрос:

```json
{"action":"submit_quiz","user_id":1,"quiz_id":1,"question_ids":[1,2],"answer_ids":[1,3]}
```

Ответ:

```json
{"ok":true,"correct":2,"total":2}
```

**Ошибка**

```json
{"ok":false,"error":"invalid credentials"}
```

---

## 6. Проверка сервера вручную (TCP)

```bash
printf '%s\n' '{"action":"list_courses"}' | nc 127.0.0.1 8765
```

На Windows можно использовать PowerShell или `nc` из WGit.

---

Лицензия учебного проекта — по условиям вашей кафедры.
