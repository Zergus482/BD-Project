using System.Text;
using System.Text.Json;
using System.Windows;

namespace LmsClient.Wpf;

public partial class MainWindow : Window
{
    private int? _userId;
    private int _lastQuizId;
    private readonly List<int> _lastQuizQuestionIds = new();

    // Создает окно клиента и инициализирует компоненты WPF.
    public MainWindow()
    {
        InitializeComponent();
    }

    // Проверяет корректность host/port из UI и возвращает endpoint.
    private bool TryGetEndpoint(out string host, out int port)
    {
        host = TxtHost.Text.Trim();
        if (string.IsNullOrWhiteSpace(host))
        {
            host = "127.0.0.1";
        }

        if (!int.TryParse(TxtPort.Text.Trim(), out port) || port <= 0 || port > 65535)
        {
            MessageBox.Show("Некорректный порт.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return false;
        }

        return true;
    }

    // Добавляет текст ответа в лог, пытаясь красиво отформатировать JSON.
    private void AppendLog(string raw)
    {
        string pretty;
        try
        {
            using var doc = JsonDocument.Parse(raw);
            pretty = JsonSerializer.Serialize(doc, new JsonSerializerOptions { WriteIndented = true });
        }
        catch
        {
            pretty = raw;
        }

        TxtLog.AppendText($"[{DateTime.Now:HH:mm:ss}]{Environment.NewLine}{pretty}{Environment.NewLine}{Environment.NewLine}");
        TxtLog.ScrollToEnd();
    }

    // Пытается извлечь ok/error/user_id из JSON-ответа сервера.
    private static bool TryParseOk(string json, out bool ok, out string? error, out int? userId)
    {
        ok = false;
        error = null;
        userId = null;
        try
        {
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;

            if (root.TryGetProperty("ok", out var okEl) && okEl.ValueKind == JsonValueKind.True || okEl.ValueKind == JsonValueKind.False)
            {
                ok = okEl.GetBoolean();
            }

            if (root.TryGetProperty("error", out var errEl) && errEl.ValueKind == JsonValueKind.String)
            {
                error = errEl.GetString();
            }

            if (root.TryGetProperty("user_id", out var uidEl) && uidEl.ValueKind == JsonValueKind.Number)
            {
                userId = uidEl.GetInt32();
            }

            return true;
        }
        catch
        {
            return false;
        }
    }

    // Отправляет JSON-запрос серверу и возвращает строку ответа.
    private async Task<string?> SendAsync(object request)
    {
        if (!TryGetEndpoint(out var host, out var port))
        {
            return null;
        }

        try
        {
            var line = JsonSerializer.Serialize(request, LmsTcpApi.JsonOpts);
            AppendLog($">>> {host}:{port}\n{line}");

            using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(5));
            var response = await LmsTcpApi.SendAsync(host, port, line, cts.Token);
            AppendLog(response);
            return response;
        }
        catch (OperationCanceledException)
        {
            MessageBox.Show("Таймаут: сервер не отвечает (5 секунд).", "Ошибка сети", MessageBoxButton.OK, MessageBoxImage.Error);
            return null;
        }
        catch (Exception ex)
        {
            MessageBox.Show(ex.Message, "Ошибка сети", MessageBoxButton.OK, MessageBoxImage.Error);
            return null;
        }
    }

    // Обновляет текст сессии в верхней панели.
    private void RefreshSessionText()
    {
        if (_userId is { } id)
        {
            TxtSession.Text = $"Вход выполнен, user_id={id}";
            BtnLogout.IsEnabled = true;
        }
        else
        {
            TxtSession.Text = "Не выполнен вход";
            BtnLogout.IsEnabled = false;
        }
    }

    // Проверяет наличие активной сессии перед действиями, требующими login.
    private bool EnsureLoggedIn()
    {
        if (_userId is not null)
        {
            return true;
        }

        MessageBox.Show("Сначала выполните вход.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
        return false;
    }

    // Выполняет выход из локальной сессии (без запроса на сервер).
    private void BtnLogout_Click(object sender, RoutedEventArgs e)
    {
        _userId = null;
        RefreshSessionText();
    }

    // Регистрирует пользователя на сервере по полям формы.
    private async void BtnRegister_Click(object sender, RoutedEventArgs e)
    {
        var name = TxtRegName.Text.Trim();
        var email = TxtRegEmail.Text.Trim();
        var password = TxtRegPassword.Password;
        var role = (CmbRole.Text ?? "student").Trim();

        if (name.Length == 0 || email.Length == 0 || password.Length == 0)
        {
            MessageBox.Show("Заполните name, email и password.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var resp = await SendAsync(new
        {
            action = "register",
            name,
            email,
            password,
            role
        });

        if (resp is null)
        {
            return;
        }

        if (TryParseOk(resp, out var ok, out var error, out var userId) && ok)
        {
            if (userId is not null)
            {
                _userId = userId;
                RefreshSessionText();
            }
            MessageBox.Show("Регистрация успешна.", "LMS", MessageBoxButton.OK, MessageBoxImage.Information);
        }
        else if (!string.IsNullOrWhiteSpace(error))
        {
            MessageBox.Show(error, "Ошибка регистрации", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
    }

    // Выполняет вход и сохраняет user_id в текущей сессии клиента.
    private async void BtnLogin_Click(object sender, RoutedEventArgs e)
    {
        var email = TxtLoginEmail.Text.Trim();
        var password = TxtLoginPassword.Password;
        if (email.Length == 0 || password.Length == 0)
        {
            MessageBox.Show("Введите email и password.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var resp = await SendAsync(new { action = "login", email, password });
        if (resp is null)
        {
            return;
        }

        _userId = null;
        if (TryParseOk(resp, out var ok, out var error, out var userId) && ok && userId is not null)
        {
            _userId = userId.Value;
        }
        else if (!string.IsNullOrWhiteSpace(error))
        {
            MessageBox.Show(error, "Ошибка входа", MessageBoxButton.OK, MessageBoxImage.Warning);
        }

        RefreshSessionText();
    }

    // Запрашивает и выводит список курсов.
    private async void BtnListCourses_Click(object sender, RoutedEventArgs e)
    {
        await SendAsync(new { action = "list_courses" });
    }

    // Отправляет запрос на запись текущего пользователя в курс.
    private async void BtnEnroll_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn())
        {
            return;
        }

        if (!int.TryParse(TxtCourseId.Text.Trim(), out var courseId))
        {
            MessageBox.Show("Введите корректный Course ID.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new
        {
            action = "enroll",
            user_id = _userId!.Value,
            course_id = courseId
        });
    }

    // Запрашивает уроки по введенному Course ID.
    private async void BtnListLessons_Click(object sender, RoutedEventArgs e)
    {
        if (!int.TryParse(TxtCourseId.Text.Trim(), out var courseId))
        {
            MessageBox.Show("Введите корректный Course ID.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new
        {
            action = "list_lessons",
            course_id = courseId
        });
    }

    // Запрашивает список заданий по введенному Course ID.
    private async void BtnListAssignments_Click(object sender, RoutedEventArgs e)
    {
        if (!int.TryParse(TxtCourseId.Text.Trim(), out var courseId))
        {
            MessageBox.Show("Введите корректный Course ID.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new
        {
            action = "list_assignments",
            course_id = courseId
        });
    }

    // Отправляет решение задания (assignment_id + file_url).
    private async void BtnSubmitAssignment_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn())
        {
            return;
        }

        if (!int.TryParse(TxtAssignmentId.Text.Trim(), out var assignmentId))
        {
            MessageBox.Show("Введите корректный Assignment ID.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var fileUrl = TxtFileUrl.Text.Trim();
        if (fileUrl.Length == 0)
        {
            MessageBox.Show("Введите URL файла.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new
        {
            action = "submit_assignment",
            user_id = _userId!.Value,
            assignment_id = assignmentId,
            file_url = fileUrl
        });
    }

    // Загружает тест и подготавливает список question_id для дальнейшей отправки ответов.
    private async void BtnLoadQuiz_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn())
        {
            return;
        }

        if (!int.TryParse(TxtQuizId.Text.Trim(), out var quizId))
        {
            MessageBox.Show("Введите корректный Quiz ID.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var resp = await SendAsync(new { action = "get_quiz", quiz_id = quizId });
        if (resp is null)
        {
            return;
        }

        _lastQuizQuestionIds.Clear();
        _lastQuizId = quizId;

        try
        {
            using var doc = JsonDocument.Parse(resp);
            if (!doc.RootElement.TryGetProperty("questions", out var questions))
            {
                return;
            }

            var helper = new StringBuilder();
            helper.AppendLine("Подсказка: внесите ответы в поле ниже как questionId:answerId,questionId:answerId");
            foreach (var q in questions.EnumerateArray())
            {
                var qid = q.GetProperty("id").GetInt32();
                _lastQuizQuestionIds.Add(qid);
                helper.Append($"Q{qid}: ");
                if (q.TryGetProperty("answers", out var answers))
                {
                    var first = true;
                    foreach (var a in answers.EnumerateArray())
                    {
                        if (!first)
                        {
                            helper.Append(" | ");
                        }
                        first = false;
                        helper.Append($"{a.GetProperty("id").GetInt32()}={a.GetProperty("text").GetString()}");
                    }
                }
                helper.AppendLine();
            }

            AppendLog(helper.ToString());
        }
        catch
        {
            // Ничего не делаем: сырой JSON уже записан в лог.
        }
    }

    // Отправляет ответы на тест в формате пар question_id/answer_id.
    private async void BtnSubmitQuiz_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn())
        {
            return;
        }

        if (_lastQuizQuestionIds.Count == 0)
        {
            MessageBox.Show("Сначала нажмите Load quiz.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        if (!TryParseQuizPairs(TxtQuizAnswers.Text, out var questionIds, out var answerIds))
        {
            MessageBox.Show("Формат: questionId:answerId,questionId:answerId", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new
        {
            action = "submit_quiz",
            user_id = _userId!.Value,
            quiz_id = _lastQuizId,
            question_ids = questionIds,
            answer_ids = answerIds
        });
    }

    // Разбирает строку вида "1:2,3:8" в два массива question_ids и answer_ids.
    private static bool TryParseQuizPairs(string input, out List<int> qIds, out List<int> aIds)
    {
        qIds = new List<int>();
        aIds = new List<int>();
        if (string.IsNullOrWhiteSpace(input))
        {
            return false;
        }

        var parts = input.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        foreach (var part in parts)
        {
            var pair = part.Split(':', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
            if (pair.Length != 2)
            {
                return false;
            }

            if (!int.TryParse(pair[0], out var qid) || !int.TryParse(pair[1], out var aid))
            {
                return false;
            }

            qIds.Add(qid);
            aIds.Add(aid);
        }

        return qIds.Count > 0 && qIds.Count == aIds.Count;
    }
}
