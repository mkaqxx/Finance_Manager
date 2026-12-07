#include "core/api_handler.h"
#include <windows.h>
#include <filesystem>
#include <cstdio>


//преобразование пути к файлу в корректный file:/// URI с процентным кодированием для WebView2
static std::string path_to_file_uri(const std::filesystem::path& p) {
    auto u8_str = p.generic_u8string();
    std::string url = "file://";
    if (u8_str.empty() || u8_str[0] != u8'/') {
        url += "/";
    }

    auto is_safe = [](unsigned char c) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return true;
        switch (c) {
            case '-': case '_': case '.': case '~':
            case '!': case '*': case '\'': case '(': case ')':
            case '/': case ':':
                return true;
            default:
                return false;
        }
    };

    char hex_buf[4];
    for (char8_t c8 : u8_str) {
        auto byte = static_cast<unsigned char>(c8);
        if (is_safe(byte)) {
            url += static_cast<char>(byte);
        } else {
            snprintf(hex_buf, sizeof(hex_buf), "%%%02X", byte);
            url += hex_buf;
        }
    }
    return url;
}

//главная точка входа приложения win32
int WINAPI WinMain(HINSTANCE hInt, HINSTANCE hPrevInst, LPSTR lpCmdLine, int nCmdShow) {
    //буфер для пути к исполняемому файлу
    wchar_t exeBuffer[MAX_PATH];
    std::filesystem::path exeDir;
    //определение директории исполняемого файла
    if (GetModuleFileNameW(nullptr, exeBuffer, MAX_PATH) > 0) {
        exeDir = std::filesystem::path(exeBuffer).parent_path();
    } else {
        exeDir = std::filesystem::current_path();
    }

    //создание объекта финансового менеджера с хранением data.json рядом с .exe
    Finance_manager manager(exeDir / "data.json");
    //создание окна webview с включенным контекстным меню
    webview::webview w(true, nullptr);
    //установка заголовка окна
    w.set_title("Finance Manager");
    //установка начального размера окна
    w.set_size(1280, 800, WEBVIEW_HINT_NONE);

    //получение дескриптора окна
    HWND hwnd = nullptr;
    auto win_res = w.window();
    if (win_res.has_value()) {
        hwnd = static_cast<HWND>(win_res.value());
    }
    //запасной поиск окна по заголовку
    if (!hwnd) {
        hwnd = FindWindowA(nullptr, "Finance Manager");
    }
    //получение дескриптора модуля
    HINSTANCE hInst = GetModuleHandle(nullptr);

    //загрузка большой и малой иконок из ресурсов
    HICON hIconLarge = (HICON)LoadImage(hInst, "MAINICON", IMAGE_ICON,
                                        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
    HICON hIconSmall = (HICON)LoadImage(hInst, "MAINICON", IMAGE_ICON,
                                        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);

    //установка иконок для окна приложения
    if (hwnd) {
        if (hIconLarge) SendMessage(hwnd, WM_SETICON, ICON_BIG, (LPARAM)hIconLarge);
        if (hIconSmall) SendMessage(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)hIconSmall);
    }

    //создание обработчика api и регистрация всех биндингов
    ApiHandler api(manager, w);
    api.register_all();

    //поиск пути к index.html в возможных расположениях
    std::filesystem::path html_path = exeDir / "assets" / "index.html";
    if (!std::filesystem::exists(html_path)) {
        html_path = exeDir / ".." / "assets" / "index.html";
    }
    if (!std::filesystem::exists(html_path)) {
        html_path = std::filesystem::current_path() / "assets" / "index.html";
    }
    if (!std::filesystem::exists(html_path)) {
        html_path = std::filesystem::current_path() / ".." / "assets" / "index.html";
    }

    //приведение пути к абсолютному и нормализованному виду (без префикса \\?\, в отличие от canonical)
    if (std::filesystem::exists(html_path)) {
        html_path = std::filesystem::absolute(html_path).lexically_normal();
    }
    //загрузка страницы в webview с корректным percent-encoded URL (поддерживающим кириллицу и пробелы)
    w.navigate(path_to_file_uri(html_path));
    //запуск главного цикла приложения
    w.run();
    return 0;
}
