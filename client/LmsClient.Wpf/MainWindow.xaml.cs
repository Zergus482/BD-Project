using System.Collections.Generic;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;

namespace LmsClient.Wpf;

public partial class MainWindow : Window
{
    private int? _userId;
    private int _currentQuizId;
    private readonly List<QuizQuestionHost> _quizHosts = new();

    public MainWindow()
    {
        InitializeComponent();
    }

    private sealed class QuizQuestionHost
    {
        public int QuestionId { get; init; }
        public List<RadioButton> Radios { get; } = new();
    }

    private bool TryGetEndpoint(out string host, out int port)
    {
        host = TxtHost.Text.Trim();
        if (string.IsNullOrEmpty(host))
            host = "127.0.0.1";
        if (!int.TryParse(TxtPort.Text.Trim(), out port) || port <= 0 || port > 65535)
        {
            MessageBox.Show("Укажите корректный порт (1–65535).", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            host = "";
            return false;
        }

        return true;
    }

    private void LogResponse(string raw)
    {
        string text;
        try
        {
            using var doc = JsonDocument.Parse(raw);
            text = JsonSerializer.Serialize(doc, new JsonSerializerOptions { WriteIndented = true });
        }
        catch
        {
            text = raw;
        }

        var stamp = DateTime.Now.ToString("HH:mm:ss");
        TxtLog.AppendText($"--- {stamp} ---\r\n{text}\r\n\r\n");
        TxtLog.ScrollToEnd();
    }

    private async Task<string?> SendAsync(string jsonLine)
    {
        if (!TryGetEndpoint(out var host, out var port))
            return null;
        try
        {
            Mouse.OverrideCursor = Cursors.Wait;
            var resp = await LmsTcpApi.SendAsync(host, port, jsonLine).ConfigureAwait(true);
            LogResponse(resp);
            return resp;
        }
        catch (Exception ex)
        {
            MessageBox.Show(ex.Message, "Ошибка сети", MessageBoxButton.OK, MessageBoxImage.Error);
            return null;
        }
        finally
        {
            Mouse.OverrideCursor = null;
        }
    }

    private void UpdateSessionUi()
    {
        if (_userId is { } id)
        {
            TxtSession.Text = $"Вошли: id={id}";
            BtnLogout.IsEnabled = true;
        }
        else
        {
            TxtSession.Text = "Не выполнен вход";
            BtnLogout.IsEnabled = false;
        }
    }

    private void BtnLogout_Click(object sender, RoutedEventArgs e)
    {
        _userId = null;
        UpdateSessionUi();
    }

    private async void BtnLogin_Click(object sender, RoutedEventArgs e)
    {
        var email = TxtLoginEmail.Text.Trim();
        var password = TxtLoginPassword.Password;
        if (string.IsNullOrEmpty(email) || string.IsNullOrEmpty(password))
        {
            MessageBox.Show("Введите email и пароль.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var req = new { action = "login", email, password };
        var line = JsonSerializer.Serialize(req, LmsTcpApi.JsonOpts);
        var resp = await SendAsync(line);
        if (resp is null)
            return;

        try
        {
            using var doc = JsonDocument.Parse(resp);
            var root = doc.RootElement;
            if (root.TryGetProperty("ok", out var ok) && ok.GetBoolean() &&
                root.TryGetProperty("user_id", out var uid))
            {
                _userId = uid.GetInt32();
                UpdateSessionUi();
                MessageBox.Show("Вход выполнен.", "LMS", MessageBoxButton.OK, MessageBoxImage.Information);
            }
            else
            {
                _userId = null;
                UpdateSessionUi();
            }
        }
        catch
        {
            _userId = null;
            UpdateSessionUi();
        }
    }

    private async void BtnRegister_Click(object sender, RoutedEventArgs e)
    {
        var name = TxtRegName.Text.Trim();
        var email = TxtRegEmail.Text.Trim();
        var password = TxtRegPassword.Password;
        var roleItem = CmbRole.SelectedItem as ComboBoxItem;
        var role = roleItem?.Content?.ToString()?.Trim().ToLowerInvariant() ?? "student";

        if (string.IsNullOrEmpty(name) || string.IsNullOrEmpty(email) || string.IsNullOrEmpty(password))
        {
            MessageBox.Show("Заполните имя, email и пароль.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var req = new Dictionary<string, object?>
        {
            ["action"] = "register",
            ["name"] = name,
            ["email"] = email,
            ["password"] = password,
            ["role"] = role
        };
        var line = JsonSerializer.Serialize(req, LmsTcpApi.JsonOpts);
        await SendAsync(line);
    }

    private async void BtnRefreshCourses_Click(object sender, RoutedEventArgs e)
    {
        var req = new { action = "list_courses" };
        var line = JsonSerializer.Serialize(req, LmsTcpApi.JsonOpts);
        var resp = await SendAsync(line);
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
                    Teacher = c.TryGetProperty("teacher", out var te) ? te.GetString() ?? "" : "",
                    Description = c.TryGetProperty("description", out var d) ? d.GetString() ?? "" : ""
                });
            }

            GridCourses.ItemsSource = list;
        }
        catch
        {
            /* ответ уже в логе */
        }
    }

    private async void BtnEnroll_Click(object sender, RoutedEventArgs e)
    {
        if (_userId is not { } uid)
        {
            MessageBox.Show("Сначала войдите в систему.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        int courseId;
        if (GridCourses.SelectedItem is CourseRow sel)
            courseId = sel.Id;
        else if (!int.TryParse(TxtEnrollCourseId.Text.Trim(), out courseId))
        {
            MessageBox.Show("Выберите курс в таблице или введите ID курса.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var req = new { action = "enroll", user_id = uid, course_id = courseId };
        var line = JsonSerializer.Serialize(req, LmsTcpApi.JsonOpts);
        await SendAsync(line);
    }

    private async void BtnLoadLessons_Click(object sender, RoutedEventArgs e)
    {
        if (!int.TryParse(TxtLessonsCourseId.Text.Trim(), out var cid))
        {
            MessageBox.Show("Введите ID курса.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var req = new { action = "list_lessons", course_id = cid };
        var line = JsonSerializer.Serialize(req, LmsTcpApi.JsonOpts);
        var resp = await SendAsync(line);
        if (resp is null)
            return;

        try
        {
            using var doc = JsonDocument.Parse(resp);
            if (!doc.RootElement.TryGetProperty("lessons", out var arr))
                return;
            var list = new List<LessonRow>();
            foreach (var l in arr.EnumerateArray())
            {
                list.Add(new LessonRow
                {
                    Id = l.GetProperty("id").GetInt32(),
                    Title = l.TryGetProperty("title", out var t) ? t.GetString() ?? "" : "",
                    ModuleTitle = l.TryGetProperty("module_title", out var m) ? m.GetString() ?? "" : "",
                    Content = l.TryGetProperty("content", out var c) ? c.GetString() ?? "" : ""
                });
            }

            GridLessons.ItemsSource = list;
        }
        catch
        {
            /* лог */
        }
    }

    private async void BtnLoadAssignments_Click(object sender, RoutedEventArgs e)
    {
        if (!int.TryParse(TxtAssignCourseId.Text.Trim(), out var cid))
        {
            MessageBox.Show("Введите ID курса.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var req = new { action = "list_assignments", course_id = cid };
        var line = JsonSerializer.Serialize(req, LmsTcpApi.JsonOpts);
        var resp = await SendAsync(line);
        if (resp is null)
            return;

        try
        {
            using var doc = JsonDocument.Parse(resp);
            if (!doc.RootElement.TryGetProperty("assignments", out var arr))
                return;
            var list = new List<AssignmentRow>();
            foreach (var a in arr.EnumerateArray())
            {
                list.Add(new AssignmentRow
                {
                    Id = a.GetProperty("id").GetInt32(),
                    Description = a.TryGetProperty("description", out var d) ? d.GetString() ?? "" : "",
                    Deadline = a.TryGetProperty("deadline", out var dl) ? dl.GetString() ?? "" : ""
                });
            }

            GridAssignments.ItemsSource = list;
        }
        catch
        {
            /* лог */
        }
    }

    private async void BtnSubmitAssignment_Click(object sender, RoutedEventArgs e)
    {
        if (_userId is not { } uid)
        {
            MessageBox.Show("Сначала войдите в систему.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        if (!int.TryParse(TxtSubmitAssignId.Text.Trim(), out var aid))
        {
            MessageBox.Show("Введите ID задания.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var url = TxtSubmitFileUrl.Text.Trim();
        if (string.IsNullOrEmpty(url))
        {
            MessageBox.Show("Укажите URL файла.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var sub = new
        {
            action = "submit_assignment",
            user_id = uid,
            assignment_id = aid,
            file_url = url
        };
        var line = JsonSerializer.Serialize(sub, LmsTcpApi.JsonOpts);
        await SendAsync(line);
    }

    private async void BtnLoadQuiz_Click(object sender, RoutedEventArgs e)
    {
        await LoadQuizAsync();
    }

    private async Task LoadQuizAsync()
    {
        if (_userId is null)
        {
            MessageBox.Show("Сначала войдите в систему.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        if (!int.TryParse(TxtQuizId.Text.Trim(), out var qid))
        {
            MessageBox.Show("Введите ID теста.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var getReq = new { action = "get_quiz", quiz_id = qid };
        var line = JsonSerializer.Serialize(getReq, LmsTcpApi.JsonOpts);
        var resp = await SendAsync(line);
        if (resp is null)
            return;

        QuizQuestionsPanel.Children.Clear();
        _quizHosts.Clear();
        _currentQuizId = qid;

        try
        {
            using var doc = JsonDocument.Parse(resp);
            var root = doc.RootElement;
            if (!root.TryGetProperty("ok", out var ok) || !ok.GetBoolean() ||
                !root.TryGetProperty("questions", out var questions))
            {
                MessageBox.Show("Не удалось разобрать тест (см. вкладку «Ответ сервера»).", "LMS",
                    MessageBoxButton.OK, MessageBoxImage.Warning);
                return;
            }

            foreach (var q in questions.EnumerateArray())
            {
                var qidEl = q.GetProperty("id").GetInt32();
                var qtext = q.TryGetProperty("text", out var qt) ? qt.GetString() ?? "" : "";
                var host = new QuizQuestionHost { QuestionId = qidEl };

                var gb = new GroupBox
                {
                    Header = $"Вопрос {qidEl}",
                    Margin = new Thickness(0, 0, 0, 12),
                    Background = (Brush)FindResource("CardBrush"),
                    Foreground = new SolidColorBrush(Color.FromRgb(30, 41, 59))
                };
                var outer = new StackPanel { Margin = new Thickness(8) };
                outer.Children.Add(new TextBlock
                {
                    Text = qtext,
                    TextWrapping = TextWrapping.Wrap,
                    Margin = new Thickness(0, 0, 0, 8),
                    FontSize = 14
                });

                var sp = new StackPanel();
                if (q.TryGetProperty("answers", out var answers))
                {
                    foreach (var a in answers.EnumerateArray())
                    {
                        var aid = a.GetProperty("id").GetInt32();
                        var atxt = a.TryGetProperty("text", out var at) ? at.GetString() ?? "" : "";
                        var rb = new RadioButton
                        {
                            Content = atxt,
                            Tag = aid,
                            GroupName = "QuizQ_" + qidEl,
                            Margin = new Thickness(0, 2, 0, 2)
                        };
                        host.Radios.Add(rb);
                        sp.Children.Add(rb);
                    }
                }

                outer.Children.Add(sp);
                gb.Content = outer;
                QuizQuestionsPanel.Children.Add(gb);
                _quizHosts.Add(host);
            }
        }
        catch (Exception ex)
        {
            MessageBox.Show(ex.Message, "Ошибка разбора теста", MessageBoxButton.OK, MessageBoxImage.Error);
        }
    }

    private async void BtnSubmitQuiz_Click(object sender, RoutedEventArgs e)
    {
        if (_userId is not { } uid)
        {
            MessageBox.Show("Сначала войдите в систему.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        if (_quizHosts.Count == 0)
        {
            MessageBox.Show("Сначала загрузите тест.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var qIds = new List<int>();
        var aIds = new List<int>();

        foreach (var host in _quizHosts)
        {
            RadioButton? picked = null;
            foreach (var rb in host.Radios)
            {
                if (rb.IsChecked == true)
                {
                    picked = rb;
                    break;
                }
            }

            if (picked?.Tag is not int aid)
                continue;

            qIds.Add(host.QuestionId);
            aIds.Add(aid);
        }

        if (qIds.Count == 0)
        {
            MessageBox.Show("Отметьте хотя бы один ответ.", "LMS", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        var submit = new
        {
            action = "submit_quiz",
            user_id = uid,
            quiz_id = _currentQuizId,
            question_ids = qIds,
            answer_ids = aIds
        };
        var line = JsonSerializer.Serialize(submit, LmsTcpApi.JsonOpts);
        await SendAsync(line);
    }

    private sealed class CourseRow
    {
        public int Id { get; init; }
        public string Title { get; init; } = "";
        public string Teacher { get; init; } = "";
        public string Description { get; init; } = "";
    }

    private sealed class LessonRow
    {
        public int Id { get; init; }
        public string Title { get; init; } = "";
        public string ModuleTitle { get; init; } = "";
        public string Content { get; init; } = "";
    }

    private sealed class AssignmentRow
    {
        public int Id { get; init; }
        public string Description { get; init; } = "";
        public string Deadline { get; init; } = "";
    }
}
