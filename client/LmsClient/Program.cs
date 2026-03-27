using System.Net.Sockets;
using System.Text;
using System.Text.Json;

namespace LmsClient;

internal static class Program
{
    private static readonly JsonSerializerOptions JsonOpts = new()
    {
        PropertyNamingPolicy = JsonNamingPolicy.SnakeCaseLower,
        WriteIndented = false
    };

    private static string _host = "127.0.0.1";
    private static int _port = 8765;
    private static int? _userId;
    private static string _userName = "";

    // Отправляет один JSON-запрос на TCP-сервер и возвращает одну JSON-строку ответа.
    private static async Task<string> SendAsync(string jsonLine, CancellationToken ct = default)
    {
        using var client = new TcpClient();
        await client.ConnectAsync(_host, _port, ct).ConfigureAwait(false);
        await using var stream = client.GetStream();
        var bytes = Encoding.UTF8.GetBytes(jsonLine + "\n");
        await stream.WriteAsync(bytes, ct).ConfigureAwait(false);

        using var reader = new StreamReader(stream, Encoding.UTF8, leaveOpen: false);
        var line = await reader.ReadLineAsync(ct).ConfigureAwait(false);
        return line ?? "";
    }

    // Печатает JSON красиво (pretty-print), либо исходную строку если это невалидный JSON.
    private static void PrintJson(string line)
    {
        try
        {
            using var doc = JsonDocument.Parse(line);
            Console.WriteLine(JsonSerializer.Serialize(doc, new JsonSerializerOptions { WriteIndented = true }));
        }
        catch
        {
            Console.WriteLine(line);
        }
    }

    // Точка входа консольного клиента: меню и цикл обработки команд пользователя.
    private static async Task Main()
    {
        Console.OutputEncoding = Encoding.UTF8;
        Console.WriteLine("LMS TCP client (JSON one line per request)");
        Console.Write("Host [127.0.0.1]: ");
        var h = Console.ReadLine();
        if (!string.IsNullOrWhiteSpace(h))
            _host = h.Trim();
        Console.Write("Port [8765]: ");
        var p = Console.ReadLine();
        if (int.TryParse(p, out var pi))
            _port = pi;

        while (true)
        {
            Console.WriteLine();
            Console.WriteLine("1) Register   2) Login   3) List courses   4) Enroll");
            Console.WriteLine("5) Lessons    6) Assignments & submit   7) Take quiz   0) Exit");
            Console.Write("> ");
            var k = Console.ReadLine();
            try
            {
                switch (k?.Trim())
                {
                    case "1":
                        await RegisterAsync();
                        break;
                    case "2":
                        await LoginAsync();
                        break;
                    case "3":
                        await ListCoursesAsync();
                        break;
                    case "4":
                        await EnrollAsync();
                        break;
                    case "5":
                        await ListLessonsAsync();
                        break;
                    case "6":
                        await AssignmentsAsync();
                        break;
                    case "7":
                        await QuizAsync();
                        break;
                    case "0":
                        return;
                    default:
                        Console.WriteLine("Unknown option.");
                        break;
                }
            }
            catch (Exception ex)
            {
                Console.WriteLine("Error: " + ex.Message);
            }
        }
    }

    // Регистрирует нового пользователя через action=register.
    private static async Task RegisterAsync()
    {
        Console.Write("Name: ");
        var name = Console.ReadLine() ?? "";
        Console.Write("Email: ");
        var email = Console.ReadLine() ?? "";
        Console.Write("Password: ");
        var password = Console.ReadLine() ?? "";
        Console.Write("Role [student]: ");
        var role = Console.ReadLine();
        if (string.IsNullOrWhiteSpace(role))
            role = "student";

        var req = new Dictionary<string, object?>
        {
            ["action"] = "register",
            ["name"] = name,
            ["email"] = email,
            ["password"] = password,
            ["role"] = role
        };
        var line = JsonSerializer.Serialize(req, JsonOpts);
        var resp = await SendAsync(line);
        PrintJson(resp);
    }

    // Выполняет вход и сохраняет user_id текущей сессии.
    private static async Task LoginAsync()
    {
        Console.Write("Email: ");
        var email = Console.ReadLine() ?? "";
        Console.Write("Password: ");
        var password = Console.ReadLine() ?? "";

        var req = new { action = "login", email, password };
        var line = JsonSerializer.Serialize(req, JsonOpts);
        var resp = await SendAsync(line);
        PrintJson(resp);

        using var doc = JsonDocument.Parse(resp);
        if (doc.RootElement.TryGetProperty("ok", out var ok) && ok.GetBoolean() &&
            doc.RootElement.TryGetProperty("user_id", out var uid))
        {
            _userId = uid.GetInt32();
            _userName = doc.RootElement.TryGetProperty("name", out var nm)
                ? nm.GetString() ?? ""
                : "";
            Console.WriteLine($"Session user_id={_userId} ({_userName})");
        }
        else
        {
            _userId = null;
        }
    }

    // Загружает и показывает список курсов.
    private static async Task ListCoursesAsync()
    {
        var req = new { action = "list_courses" };
        var line = JsonSerializer.Serialize(req, JsonOpts);
        var resp = await SendAsync(line);
        PrintJson(resp);
    }

    // Записывает текущего пользователя на выбранный курс.
    private static async Task EnrollAsync()
    {
        RequireUser();
        Console.Write("Course id: ");
        if (!int.TryParse(Console.ReadLine(), out var cid))
        {
            Console.WriteLine("Invalid id.");
            return;
        }

        var req = new { action = "enroll", user_id = _userId!.Value, course_id = cid };
        var line = JsonSerializer.Serialize(req, JsonOpts);
        var resp = await SendAsync(line);
        PrintJson(resp);
    }

    // Загружает и выводит уроки по ID курса.
    private static async Task ListLessonsAsync()
    {
        Console.Write("Course id: ");
        if (!int.TryParse(Console.ReadLine(), out var cid))
        {
            Console.WriteLine("Invalid id.");
            return;
        }

        var req = new { action = "list_lessons", course_id = cid };
        var line = JsonSerializer.Serialize(req, JsonOpts);
        var resp = await SendAsync(line);
        PrintJson(resp);
    }

    // Загружает задания курса и при желании отправляет решение.
    private static async Task AssignmentsAsync()
    {
        RequireUser();
        Console.Write("Course id: ");
        if (!int.TryParse(Console.ReadLine(), out var cid))
        {
            Console.WriteLine("Invalid id.");
            return;
        }

        var listReq = new { action = "list_assignments", course_id = cid };
        var resp = await SendAsync(JsonSerializer.Serialize(listReq, JsonOpts));
        PrintJson(resp);

        Console.Write("Submit? (y/N): ");
        if (!string.Equals(Console.ReadLine(), "y", StringComparison.OrdinalIgnoreCase))
            return;

        Console.Write("Assignment id: ");
        if (!int.TryParse(Console.ReadLine(), out var aid))
            return;
        Console.Write("File URL: ");
        var url = Console.ReadLine() ?? "";

        var sub = new
        {
            action = "submit_assignment",
            user_id = _userId!.Value,
            assignment_id = aid,
            file_url = url
        };
        var r2 = await SendAsync(JsonSerializer.Serialize(sub, JsonOpts));
        PrintJson(r2);
    }

    // Загружает тест, собирает ответы пользователя и отправляет результат.
    private static async Task QuizAsync()
    {
        RequireUser();
        Console.Write("Quiz id (seed: 1 or 2): ");
        if (!int.TryParse(Console.ReadLine(), out var qid))
            return;

        var getReq = new { action = "get_quiz", quiz_id = qid };
        var resp = await SendAsync(JsonSerializer.Serialize(getReq, JsonOpts));
        PrintJson(resp);

        using var doc = JsonDocument.Parse(resp);
        if (!doc.RootElement.TryGetProperty("ok", out var ok) || !ok.GetBoolean())
            return;
        if (!doc.RootElement.TryGetProperty("questions", out var questions))
            return;

        var qIds = new List<int>();
        var aIds = new List<int>();

        foreach (var q in questions.EnumerateArray())
        {
            var qidEl = q.GetProperty("id").GetInt32();
            var text = q.GetProperty("text").GetString();
            Console.WriteLine();
            Console.WriteLine($"Q{qidEl}: {text}");
            var answers = q.GetProperty("answers");
            var list = answers.EnumerateArray().ToList();
            for (var i = 0; i < list.Count; i++)
            {
                var a = list[i];
                Console.WriteLine($"  {i + 1}) [{a.GetProperty("id").GetInt32()}] {a.GetProperty("text").GetString()}");
            }

            Console.Write("Your choice (1-n): ");
            if (!int.TryParse(Console.ReadLine(), out var choice) || choice < 1 || choice > list.Count)
            {
                Console.WriteLine("Skipped.");
                continue;
            }

            var picked = list[choice - 1];
            qIds.Add(qidEl);
            aIds.Add(picked.GetProperty("id").GetInt32());
        }

        if (qIds.Count == 0)
        {
            Console.WriteLine("No answers to send.");
            return;
        }

        var submit = new
        {
            action = "submit_quiz",
            user_id = _userId!.Value,
            quiz_id = qid,
            question_ids = qIds,
            answer_ids = aIds
        };
        var subLine = JsonSerializer.Serialize(submit, JsonOpts);
        var final = await SendAsync(subLine);
        PrintJson(final);
    }

    // Проверяет, что пользователь вошел в систему перед защищенными действиями.
    private static void RequireUser()
    {
        if (_userId is null)
            throw new InvalidOperationException("Login first (menu 2).");
    }
}
