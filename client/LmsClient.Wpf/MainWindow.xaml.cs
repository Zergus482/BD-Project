using System.Text;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;

namespace LmsClient.Wpf;

public partial class MainWindow : Window
{
    /// <summary>Пустое поле «Сервер»: localhost — порт SSH-туннеля к ./lms-server на удалённой машине.</summary>
    private const string DefaultLmsTcpHost = "127.0.0.1";

    /// <summary>Максимальное время на TCP-подключение, запрос к БД на сервере и ответ (удалённая сеть + PostgreSQL).</summary>
    private static readonly TimeSpan RemoteRequestTimeout = TimeSpan.FromSeconds(90);

    private int? _userId;
    private string _userRole = "student";
    private string _userName = "";
    private int _lastQuizId;
    private readonly List<int> _lastQuizQuestionIds = new();
    private SshTunnelSession? _sshTunnel;

    // Конструктор окна: при старте только экран входа.
    public MainWindow()
    {
        InitializeComponent();
        ShowAuthOnly();
    }

    protected override void OnClosing(System.ComponentModel.CancelEventArgs e)
    {
        _sshTunnel?.Dispose();
        _sshTunnel = null;
        base.OnClosing(e);
    }

    // Показывает только вкладки входа/регистрации.
    private void ShowAuthOnly()
    {
        PanelAuth.Visibility = Visibility.Visible;
        PanelMain.Visibility = Visibility.Collapsed;
        _userId = null;
        _userRole = "student";
        _userName = "";
    }

    // Показывает главное меню после успешной авторизации.
    private void ShowMainShell()
    {
        PanelAuth.Visibility = Visibility.Collapsed;
        PanelMain.Visibility = Visibility.Visible;
        var roleRu = _userRole switch
        {
            "teacher" => "преподаватель",
            "admin" => "администратор",
            _ => "студент"
        };
        TxtWelcome.Text = string.IsNullOrEmpty(_userName)
            ? $"id={_userId}, {roleRu}"
            : $"{_userName} ({roleRu})";

        var isStaff = IsTeacherOrAdmin();
        var isAdmin = IsAdminRole(_userRole);
        BtnTileTeacher.Visibility = isStaff ? Visibility.Visible : Visibility.Collapsed;
        BtnTileTeacherDb.Visibility = isStaff ? Visibility.Visible : Visibility.Collapsed;
        BtnTileAdmin.Visibility = isAdmin ? Visibility.Visible : Visibility.Collapsed;
        TxtRoleMatrix.Text = RoleMatrixText(_userRole);
        if (!isStaff)
            ShowSection(PanelStudentCourses);
        else
            ShowSection(PanelStudentCourses);
    }

    private static string RoleMatrixText(string role)
    {
        var r = role.Trim().ToLowerInvariant();
        return r switch
        {
            "admin" =>
                "Роль: администратор — полный обзор пользователей и счётчиков по всем 20 таблицам, выдача сертификатов; курсы как у преподавателя.",
            "teacher" =>
                "Роль: преподаватель — свои курсы (courses), записи студентов (enrollments), сдачи и оценки (submissions, grades), тесты курса (quizzes); без чужих паролей и без глобального списка пользователей.",
            _ =>
                "Роль: студент — каталог курсов, запись (enrollments), уроки и материалы, задания и сдачи, тесты и ответы (user_answers), комментарии, свой прогресс и сертификаты, профиль; только свои данные."
        };
    }

    // True, если пользователь может управлять курсами на сервере.
    private bool IsTeacherOrAdmin()
    {
        return string.Equals(_userRole, "teacher", StringComparison.OrdinalIgnoreCase)
               || string.Equals(_userRole, "admin", StringComparison.OrdinalIgnoreCase);
    }

    private static bool IsAdminRole(string role) =>
        string.Equals(role, "admin", StringComparison.OrdinalIgnoreCase);

    // Оставляет видимой только одну рабочую панель (студент / преподаватель / БД по ролям).
    private void ShowSection(UIElement visible)
    {
        PanelStudentCourses.Visibility = Visibility.Collapsed;
        PanelStudentStudy.Visibility = Visibility.Collapsed;
        PanelStudentDatabase.Visibility = Visibility.Collapsed;
        PanelTeacher.Visibility = Visibility.Collapsed;
        PanelTeacherDatabase.Visibility = Visibility.Collapsed;
        PanelAdmin.Visibility = Visibility.Collapsed;
        visible.Visibility = Visibility.Visible;
    }

    // Хост и порт машины, где слушает TCP LMS (не хост PostgreSQL из conninfo).
    private bool TryGetEndpoint(out string host, out int port)
    {
        host = TxtHost.Text.Trim();
        if (string.IsNullOrWhiteSpace(host))
            host = DefaultLmsTcpHost;

        if (!int.TryParse(TxtPort.Text.Trim(), out port) || port <= 0 || port > 65535)
        {
            MessageBox.Show("Некорректный порт.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return false;
        }

        return true;
    }

    // Кнопка «Подключиться»: встроенный SSH-туннель (SSH.NET), порт SSH как в ssh -p …
    private async void BtnSshTunnel_Click(object sender, RoutedEventArgs e)
    {
        if (_sshTunnel?.IsActive == true)
        {
            _sshTunnel.Dispose();
            _sshTunnel = null;
            BtnSshTunnel.Content = "Подключиться";
            return;
        }

        if (!int.TryParse(TxtPort.Text.Trim(), out var lmsPort) || lmsPort <= 0 || lmsPort > 65535)
        {
            MessageBox.Show("Укажите корректный порт LMS (тот же, что у ./lms-server).", "SSH",
                MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        if (!int.TryParse(TxtSshPort.Text.Trim(), out var sshPort) || sshPort <= 0 || sshPort > 65535)
        {
            MessageBox.Show("Укажите корректный порт SSH (например 22122).", "SSH",
                MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var user = TxtSshUser.Text.Trim();
        var host = TxtSshHost.Text.Trim();
        var remoteBind = TxtSshRemoteBind.Text.Trim();
        var password = TxtSshPassword.Password;
        if (password.Length == 0)
            password = null;

        BtnSshTunnel.IsEnabled = false;
        try
        {
            SshTunnelSession? session = null;
            await Task.Run(() =>
            {
                var s = new SshTunnelSession();
                s.Connect(user, host, sshPort, remoteBind, lmsPort, lmsPort, password);
                session = s;
            }).ConfigureAwait(true);

            _sshTunnel = session;
            TxtHost.Text = "127.0.0.1";
            TxtPort.Text = lmsPort.ToString();
            BtnSshTunnel.Content = "Отключить туннель";
        }
        catch (Exception ex)
        {
            _sshTunnel?.Dispose();
            _sshTunnel = null;
            MessageBox.Show(ex.Message, "SSH-туннель", MessageBoxButton.OK, MessageBoxImage.Error);
        }
        finally
        {
            BtnSshTunnel.IsEnabled = true;
        }
    }

    // Пишет строку в лог справа (пытается отформатировать JSON).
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

    // Разбирает стандартный ответ { ok, error?, user_id? }.
    private static bool TryParseOk(string json, out bool ok, out string? error, out int? userId)
    {
        ok = false;
        error = null;
        userId = null;
        try
        {
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            if (root.TryGetProperty("ok", out var okEl) &&
                (okEl.ValueKind == JsonValueKind.True || okEl.ValueKind == JsonValueKind.False))
            {
                ok = okEl.GetBoolean();
            }

            if (root.TryGetProperty("error", out var errEl) && errEl.ValueKind == JsonValueKind.String)
                error = errEl.GetString();

            if (root.TryGetProperty("user_id", out var uidEl) && uidEl.ValueKind == JsonValueKind.Number)
                userId = uidEl.GetInt32();

            return true;
        }
        catch
        {
            return false;
        }
    }

    // Достаёт имя и роль из ответа login (для меню и прав преподавателя).
    private static void TryParseLoginProfile(string json, out string? name, out string? role)
    {
        name = null;
        role = null;
        try
        {
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            if (root.TryGetProperty("name", out var n) && n.ValueKind == JsonValueKind.String)
                name = n.GetString();
            if (root.TryGetProperty("role", out var r) && r.ValueKind == JsonValueKind.String)
                role = r.GetString();
        }
        catch
        {
            /* игнор */
        }
    }

    // Отправляет объект как JSON на сервер и возвращает строку ответа.
    private async Task<string?> SendAsync(object request)
    {
        if (!TryGetEndpoint(out var host, out var port))
            return null;

        try
        {
            var line = JsonSerializer.Serialize(request, LmsTcpApi.JsonOpts);
            AppendLog($">>> {host}:{port}{Environment.NewLine}{line}");

            using var cts = new CancellationTokenSource(RemoteRequestTimeout);
            var response = await LmsTcpApi.SendAsync(host, port, line, cts.Token);
            AppendLog(response);
            return response;
        }
        catch (OperationCanceledException)
        {
            MessageBox.Show(
                "Превышено время ожидания (подключение или ответ после запроса к базе на сервере). " +
                "Если используете SSH-туннель: окно с «ssh -L …» должно быть открыто, в клиенте 127.0.0.1 и тот же локальный порт. " +
                "Без туннеля укажите IP машины с ./lms-server. Хост PostgreSQL (povt-cluster) сюда не вписывать.",
                "Сеть",
                MessageBoxButton.OK,
                MessageBoxImage.Warning);
            return null;
        }
        catch (Exception ex)
        {
            MessageBox.Show(ex.Message, "Ошибка сети", MessageBoxButton.OK, MessageBoxImage.Error);
            return null;
        }
    }

    // Требует выполненный вход для операций студента.
    private bool EnsureLoggedIn()
    {
        if (_userId is not null)
            return true;
        MessageBox.Show("Сначала войдите в систему.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
        return false;
    }

    // Кнопка «Выйти»: возвращает на экран входа.
    private void BtnLogout_Click(object sender, RoutedEventArgs e)
    {
        ShowAuthOnly();
        TxtLog.Clear();
    }

    // Открывает раздел «Курсы» для студента.
    private void BtnTileCourses_Click(object sender, RoutedEventArgs e)
    {
        ShowSection(PanelStudentCourses);
    }

    // Открывает раздел уроков / заданий / тестов.
    private void BtnTileStudy_Click(object sender, RoutedEventArgs e)
    {
        ShowSection(PanelStudentStudy);
    }

    // Открывает кабинет преподавателя.
    private void BtnTileTeacher_Click(object sender, RoutedEventArgs e)
    {
        if (!IsTeacherOrAdmin())
        {
            MessageBox.Show("Доступно только преподавателю или администратору.", "LMS", MessageBoxButton.OK,
                MessageBoxImage.Information);
            return;
        }

        ShowSection(PanelTeacher);
    }

    private void BtnTileStudentDb_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn())
            return;
        ShowSection(PanelStudentDatabase);
    }

    private void BtnTileTeacherDb_Click(object sender, RoutedEventArgs e)
    {
        if (!IsTeacherOrAdmin())
        {
            MessageBox.Show("Раздел для преподавателя или администратора.", "LMS", MessageBoxButton.OK,
                MessageBoxImage.Information);
            return;
        }

        ShowSection(PanelTeacherDatabase);
    }

    private void BtnTileAdmin_Click(object sender, RoutedEventArgs e)
    {
        if (!IsAdminRole(_userRole))
        {
            MessageBox.Show("Только для роли admin.", "LMS", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }

        ShowSection(PanelAdmin);
    }

    private async void BtnListRoles_Click(object sender, RoutedEventArgs e) =>
        await SendAsync(new { action = "list_roles" });

    private async void BtnListCategories_Click(object sender, RoutedEventArgs e) =>
        await SendAsync(new { action = "list_categories" });

    private async void BtnListCourseCategories_Click(object sender, RoutedEventArgs e) =>
        await SendAsync(new { action = "list_course_categories" });

    private async void BtnListMyEnrollmentsDb_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn())
            return;
        await SendAsync(new { action = "list_my_enrollments", user_id = _userId!.Value });
    }

    private async void BtnGetProfile_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn())
            return;
        await SendAsync(new { action = "get_profile", for_user_id = _userId!.Value, user_id = _userId.Value });
    }

    private async void BtnSaveProfile_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn())
            return;
        var bio = TxtProfileBio.Text.Trim();
        var bd = TxtProfileBirthDate.Text.Trim();
        await SendAsync(new
        {
            action = "update_profile",
            for_user_id = _userId!.Value,
            user_id = _userId.Value,
            bio,
            birth_date = bd
        });
    }

    private async void BtnListModules_Click(object sender, RoutedEventArgs e)
    {
        if (!int.TryParse(TxtDbCourseId.Text.Trim(), out var cid))
        {
            MessageBox.Show("Введите ID курса (модули → modules).", "LMS", MessageBoxButton.OK,
                MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new { action = "list_modules", course_id = cid });
    }

    private async void BtnListMaterials_Click(object sender, RoutedEventArgs e)
    {
        if (!int.TryParse(TxtDbLessonId.Text.Trim(), out var lid))
        {
            MessageBox.Show("Введите ID урока (материалы → materials).", "LMS", MessageBoxButton.OK,
                MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new { action = "list_materials", lesson_id = lid });
    }

    private async void BtnListMyProgress_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn())
            return;
        await SendAsync(new { action = "list_progress", for_user_id = _userId!.Value, user_id = _userId.Value });
    }

    private async void BtnListMyCertificates_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn())
            return;
        await SendAsync(new { action = "list_certificates", for_user_id = _userId!.Value, user_id = _userId.Value });
    }

    private async void BtnListComments_Click(object sender, RoutedEventArgs e)
    {
        if (!int.TryParse(TxtCommentLessonId.Text.Trim(), out var lid))
        {
            MessageBox.Show("Введите ID урока (comments).", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new { action = "list_comments", lesson_id = lid });
    }

    private async void BtnAddComment_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn())
            return;
        if (!int.TryParse(TxtCommentLessonId.Text.Trim(), out var lid))
        {
            MessageBox.Show("Введите ID урока.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var text = TxtCommentText.Text.Trim();
        if (text.Length == 0)
        {
            MessageBox.Show("Введите текст комментария.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new { action = "add_comment", user_id = _userId!.Value, lesson_id = lid, text });
    }

    private async void BtnTeacherEnrollments_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn() || !IsTeacherOrAdmin())
            return;
        if (!int.TryParse(TxtTeacherCourseForEnroll.Text.Trim(), out var cid))
        {
            MessageBox.Show("ID курса.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new { action = "list_enrollments_for_course", course_id = cid, user_id = _userId!.Value });
    }

    private async void BtnTeacherQuizzes_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn() || !IsTeacherOrAdmin())
            return;
        if (!int.TryParse(TxtTeacherCourseForQuiz.Text.Trim(), out var cid))
        {
            MessageBox.Show("ID курса.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new { action = "list_quizzes_for_course", course_id = cid });
    }

    private async void BtnTeacherSubmissions_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn() || !IsTeacherOrAdmin())
            return;
        if (!int.TryParse(TxtTeacherAssignmentId.Text.Trim(), out var aid))
        {
            MessageBox.Show("ID задания (assignments).", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new { action = "list_submissions", assignment_id = aid, user_id = _userId!.Value });
    }

    private async void BtnTeacherGrade_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn() || !IsTeacherOrAdmin())
            return;
        if (!int.TryParse(TxtGradeSubmissionId.Text.Trim(), out var sid))
        {
            MessageBox.Show("ID сдачи (submissions).", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var score = TxtGradeScore.Text.Trim();
        if (score.Length == 0)
        {
            MessageBox.Show("Введите оценку (число).", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var fb = TxtGradeFeedback.Text.Trim();
        await SendAsync(new
        {
            action = "grade_submission",
            user_id = _userId!.Value,
            submission_id = sid,
            score,
            feedback = fb
        });
    }

    private async void BtnAdminUsers_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn() || !IsAdminRole(_userRole))
            return;
        await SendAsync(new { action = "list_users", user_id = _userId!.Value });
    }

    private async void BtnAdminCounts_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn() || !IsAdminRole(_userRole))
            return;
        await SendAsync(new { action = "admin_table_counts", user_id = _userId!.Value });
    }

    private async void BtnAdminCert_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn() || !IsAdminRole(_userRole))
            return;
        if (!int.TryParse(TxtCertStudentId.Text.Trim(), out var st) ||
            !int.TryParse(TxtCertCourseId.Text.Trim(), out var cr))
        {
            MessageBox.Show("ID студента и ID курса.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new
        {
            action = "issue_certificate",
            user_id = _userId!.Value,
            student_user_id = st,
            course_id = cr
        });
    }

    // Регистрация нового пользователя; после успеха открываем главное меню.
    private async void BtnRegister_Click(object sender, RoutedEventArgs e)
    {
        var name = TxtRegName.Text.Trim();
        var email = TxtRegEmail.Text.Trim();
        var password = TxtRegPassword.Password;
        var roleItem = CmbRole.SelectedItem as ComboBoxItem;
        var role = roleItem?.Content?.ToString()?.Trim() ?? "student";

        if (name.Length == 0 || email.Length == 0 || password.Length == 0)
        {
            MessageBox.Show("Заполните все поля.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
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
            return;

        if (TryParseOk(resp, out var ok, out var error, out var uid) && ok && uid is not null)
        {
            _userId = uid;
            _userName = name;
            _userRole = role;
            ShowMainShell();
            MessageBox.Show("Регистрация прошла успешно.", "LMS", MessageBoxButton.OK, MessageBoxImage.Information);
        }
        else if (!string.IsNullOrEmpty(error))
        {
            MessageBox.Show(error, "Ошибка", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
    }

    // Вход: сохраняем id, имя, роль и переходим в меню.
    private async void BtnLogin_Click(object sender, RoutedEventArgs e)
    {
        var email = TxtLoginEmail.Text.Trim();
        var password = TxtLoginPassword.Password;
        if (email.Length == 0 || password.Length == 0)
        {
            MessageBox.Show("Введите email и пароль.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var resp = await SendAsync(new { action = "login", email, password });
        if (resp is null)
            return;

        _userId = null;
        if (TryParseOk(resp, out var ok, out var error, out var uid) && ok && uid is not null)
        {
            _userId = uid;
            TryParseLoginProfile(resp, out var nm, out var rl);
            _userName = nm ?? "";
            _userRole = string.IsNullOrWhiteSpace(rl) ? "student" : rl.Trim();
            ShowMainShell();
        }
        else if (!string.IsNullOrEmpty(error))
        {
            MessageBox.Show(error, "Вход", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
    }

    private async void BtnListCourses_Click(object sender, RoutedEventArgs e)
    {
        await SendAsync(new { action = "list_courses" });
    }

    private async void BtnEnroll_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn())
            return;
        if (!int.TryParse(TxtCourseId.Text.Trim(), out var courseId))
        {
            MessageBox.Show("Введите ID курса.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new { action = "enroll", user_id = _userId!.Value, course_id = courseId });
    }

    private async void BtnListLessons_Click(object sender, RoutedEventArgs e)
    {
        if (!int.TryParse(TxtStudyCourseId.Text.Trim(), out var courseId))
        {
            MessageBox.Show("Введите ID курса.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new { action = "list_lessons", course_id = courseId });
    }

    private async void BtnListAssignments_Click(object sender, RoutedEventArgs e)
    {
        if (!int.TryParse(TxtStudyCourseId.Text.Trim(), out var courseId))
        {
            MessageBox.Show("Введите ID курса.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new { action = "list_assignments", course_id = courseId });
    }

    private async void BtnSubmitAssignment_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn())
            return;
        if (!int.TryParse(TxtAssignmentId.Text.Trim(), out var assignmentId))
        {
            MessageBox.Show("Введите ID задания.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var url = TxtFileUrl.Text.Trim();
        if (url.Length == 0)
        {
            MessageBox.Show("Введите URL файла.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new
        {
            action = "submit_assignment",
            user_id = _userId!.Value,
            assignment_id = assignmentId,
            file_url = url
        });
    }

    private async void BtnLoadQuiz_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn())
            return;
        if (!int.TryParse(TxtQuizId.Text.Trim(), out var quizId))
        {
            MessageBox.Show("Введите ID теста.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var resp = await SendAsync(new { action = "get_quiz", quiz_id = quizId });
        if (resp is null)
            return;

        _lastQuizQuestionIds.Clear();
        _lastQuizId = quizId;

        try
        {
            using var doc = JsonDocument.Parse(resp);
            if (!doc.RootElement.TryGetProperty("questions", out var questions))
                return;

            var helper = new StringBuilder();
            helper.AppendLine("Подсказка: ответы в формате questionId:answerId, ...");
            foreach (var q in questions.EnumerateArray())
            {
                var qid = q.GetProperty("id").GetInt32();
                _lastQuizQuestionIds.Add(qid);
                helper.Append($"Вопрос {qid}: ");
                if (q.TryGetProperty("answers", out var answers))
                {
                    var first = true;
                    foreach (var a in answers.EnumerateArray())
                    {
                        if (!first)
                            helper.Append(" | ");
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
            /* JSON уже в логе */
        }
    }

    private async void BtnSubmitQuiz_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn())
            return;
        if (_lastQuizQuestionIds.Count == 0)
        {
            MessageBox.Show("Сначала нажмите «Загрузить тест».", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        if (!TryParseQuizPairs(TxtQuizAnswers.Text, out var qIds, out var aIds))
        {
            MessageBox.Show("Формат: 1:2,3:4", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        await SendAsync(new
        {
            action = "submit_quiz",
            user_id = _userId!.Value,
            quiz_id = _lastQuizId,
            question_ids = qIds,
            answer_ids = aIds
        });
    }

    private static bool TryParseQuizPairs(string input, out List<int> qIds, out List<int> aIds)
    {
        qIds = new List<int>();
        aIds = new List<int>();
        if (string.IsNullOrWhiteSpace(input))
            return false;

        var parts = input.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        foreach (var part in parts)
        {
            var pair = part.Split(':', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
            if (pair.Length != 2)
                return false;
            if (!int.TryParse(pair[0], out var q) || !int.TryParse(pair[1], out var a))
                return false;
            qIds.Add(q);
            aIds.Add(a);
        }

        return qIds.Count > 0 && qIds.Count == aIds.Count;
    }

    // Загружает курсы, где текущий пользователь — преподаватель.
    private async void BtnLoadMyCourses_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn() || !IsTeacherOrAdmin())
            return;

        var resp = await SendAsync(new { action = "list_teacher_courses", user_id = _userId!.Value });
        if (resp is null)
            return;

        try
        {
            using var doc = JsonDocument.Parse(resp);
            if (!doc.RootElement.TryGetProperty("courses", out var arr))
                return;

            var list = new List<CourseRow>();
            foreach (var c in arr.EnumerateArray())
            {
                list.Add(new CourseRow
                {
                    Id = c.GetProperty("id").GetInt32(),
                    Title = c.TryGetProperty("title", out var t) ? t.GetString() ?? "" : "",
                    Description = c.TryGetProperty("description", out var d) ? d.GetString() ?? "" : "",
                    Teacher = c.TryGetProperty("teacher", out var te) ? te.GetString() ?? "" : ""
                });
            }

            GridTeacherCourses.ItemsSource = list;
        }
        catch
        {
            /* ответ в логе */
        }
    }

    // Создаёт новый курс (сервер проверит роль teacher/admin).
    private async void BtnCreateCourse_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn() || !IsTeacherOrAdmin())
            return;

        var title = TxtNewCourseTitle.Text.Trim();
        var desc = TxtNewCourseDesc.Text.Trim();
        if (title.Length == 0)
        {
            MessageBox.Show("Введите название курса.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var resp = await SendAsync(new
        {
            action = "create_course",
            user_id = _userId!.Value,
            title,
            description = desc
        });
        if (resp != null && TryParseOk(resp, out var ok, out _, out _) && ok)
        {
            TxtNewCourseTitle.Clear();
            TxtNewCourseDesc.Clear();
            BtnLoadMyCourses_Click(sender, e);
        }
    }

    // Сохраняет изменения курса (только свой teacher_id на сервере).
    private async void BtnUpdateCourse_Click(object sender, RoutedEventArgs e)
    {
        if (!EnsureLoggedIn() || !IsTeacherOrAdmin())
            return;

        if (!int.TryParse(TxtEditCourseId.Text.Trim(), out var courseId))
        {
            MessageBox.Show("Введите ID курса.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var title = TxtEditCourseTitle.Text.Trim();
        var desc = TxtEditCourseDesc.Text.Trim();
        if (title.Length == 0)
        {
            MessageBox.Show("Название не может быть пустым.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var resp = await SendAsync(new
        {
            action = "update_course",
            user_id = _userId!.Value,
            course_id = courseId,
            title,
            description = desc
        });
        if (resp != null && TryParseOk(resp, out var ok, out _, out _) && ok)
            BtnLoadMyCourses_Click(sender, e);
    }

    // При выборе строки в таблице подставляем поля для редактирования.
    private void GridTeacherCourses_OnSelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (GridTeacherCourses.SelectedItem is not CourseRow row)
            return;
        TxtEditCourseId.Text = row.Id.ToString();
        TxtEditCourseTitle.Text = row.Title;
        TxtEditCourseDesc.Text = row.Description;
    }

    private sealed class CourseRow
    {
        public int Id { get; init; }
        public string Title { get; init; } = "";
        public string Description { get; init; } = "";
        public string Teacher { get; init; } = "";
    }
}
