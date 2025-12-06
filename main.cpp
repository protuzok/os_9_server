#include <iostream>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <vector>
#include <string>
#include <filesystem> // C++17: Для роботи з файлами
#include <fstream>    // Для запису у файл
#include <chrono>     // Для вимірювання часу (кешування)
#include <ctime>      // Для форматування дати
#include <Windows.h>

#pragma comment(lib, "ws2_32.lib")

namespace fs = std::filesystem;

// === НАЛАШТУВАННЯ ===
const char* DEFAULT_PORT = "8080";
const std::string ROOT_DIR = "ServerRoot"; // Назва "пісочниці"

// === ПРОТОКОЛ (Має збігатися з Клієнтом) ===
struct RequestPacket {
    char path[256];
    char extension[16];
};

struct FileInfoPacket {
    char name[256];
    char date[32];
    long size;
};

// === СТРУКТУРА КЕШУ ===
struct Cache {
    std::chrono::steady_clock::time_point timestamp; // Коли був запит
    std::string pathKey;      // Яку папку питали
    std::string extKey;       // Яке розширення питали
    std::vector<FileInfoPacket> data; // Збережені результати
} g_cache;

// === ДОПОМІЖНІ ФУНКЦІЇ ===

// Конвертація часу файлу у рядок дати
std::string FileTimeToString(fs::file_time_type ftime) {
    // Конвертація file_time_type у time_t (трохи складно у C++, але це стандартний метод)
    auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        ftime - fs::file_time_type::clock::now() + std::chrono::system_clock::now()
    );
    std::time_t tt = std::chrono::system_clock::to_time_t(sctp);

    char buffer[32];
    ctime_s(buffer, sizeof(buffer), &tt);
    // ctime додає \n в кінці, приберемо його
    std::string result(buffer);
    if (!result.empty() && result.back() == '\n') result.pop_back();
    return result;
}

// Функція централізованого логування (Консоль + Файл)
void Log(const std::string& message) {
    // 1. Вивід у консоль (з кирилицею все ок, бо ми налаштували SetConsoleOutputCP)
    std::cout << message << std::endl;

    // 2. Запис у файл
    std::ofstream logFile("server_log.txt", std::ios::app); // mode: append
    if (logFile.is_open()) {
        // Отримуємо поточний час
        time_t now = time(0);
        char dt[30];
        ctime_s(dt, sizeof(dt), &now);
        std::string timeStr(dt);
        if (!timeStr.empty()) timeStr.pop_back(); // Видаляємо зайвий ентер

        // У файл пишемо з часовою міткою
        logFile << "[" << timeStr << "] " << message << "\n";
        logFile.close();
    }
}

// Функція для перевірки, чи відповідає рядок (text) масці (pattern)
// Підтримує '*' (багато символів) та '?' (один символ)
bool MatchPattern(const std::string& text, const std::string& pattern) {
    const char* s = text.c_str();     // Вказівник на рядок (ім'я файлу)
    const char* p = pattern.c_str();  // Вказівник на маску (*.txt)
    const char* star = nullptr;       // Де була остання зірочка
    const char* s_star = nullptr;     // Де ми були в тексті, коли зустріли зірочку

    while (*s) {
        // Якщо символи збігаються або в масці '?', рухаємось далі
        if (*p == *s || *p == '?') {
            s++;
            p++;
            continue;
        }
        // Якщо зустріли '*', запам'ятовуємо позицію і пробуємо пропустити 0 символів
        if (*p == '*') {
            star = p++;
            s_star = s;
            continue;
        }
        // Якщо не збіглося, але була зірочка -> повертаємось до зірочки 
        // і пробуємо "з'їсти" ще один символ у тексті
        if (star) {
            p = star + 1;
            s = ++s_star;
            continue;
        }
        // Якщо не збіглося і зірочки не було - це не наш файл
        return false;
    }
    // Пропускаємо зірочки в кінці маски (наприклад "test*")
    while (*p == '*') p++;

    return !*p; // Якщо дійшли до кінця маски - успіх
}

// Основна функція сканування
std::vector<FileInfoPacket> ScanDirectory(const std::string& subPath, const std::string& extFilter) {
    std::vector<FileInfoPacket> results;

    // Формуємо повний шлях: ServerRoot + / + subPath
    fs::path fullPath = fs::path(ROOT_DIR) / subPath;

    // Перевірка, чи існує папка
    if (!fs::exists(fullPath) || !fs::is_directory(fullPath)) {
        Log("[Info] Папка не знайдена: " + fullPath.string());
        return results; // Повертаємо пустий список
    }

    try {
        // Проходимо по всіх файлах у папці
        for (const auto& entry : fs::directory_iterator(fullPath)) {
            if (entry.is_regular_file()) {
                std::string fileName = entry.path().filename().string();
                // 1. Визначаємо маску. Якщо фільтр пустий, шукаємо все (*.*)
                std::string mask = extFilter.empty() ? "*.*" : extFilter;

                // 2. Перевіряємо за допомогою нашої функції
                if (MatchPattern(fileName, mask)) {
                    FileInfoPacket packet;

                    // Заповнення даними
                    strcpy_s(packet.name, fileName.c_str());
                    strcpy_s(packet.date, FileTimeToString(entry.last_write_time()).c_str());
                    packet.size = static_cast<long>(entry.file_size());

                    results.push_back(packet);
                }
            }
        }
    }
    catch (const std::exception& e) {
        Log("[Error] Помилка доступу до файлів: " + std::string(e.what()));
    }

    return results;
}

int main() {
    SetConsoleOutputCP(1251);

    // 1. Створення робочої директорії, якщо її немає
    if (!fs::exists(ROOT_DIR)) {
        fs::create_directory(ROOT_DIR);
        Log("Створено папку '" + ROOT_DIR + "'. Покладіть туди файли для тесту.");
    }

    // 2. Ініціалізація WinSock
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) return 1;

    struct addrinfo* result = NULL;
    struct addrinfo hints;
    ZeroMemory(&hints, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_PASSIVE;

    getaddrinfo(NULL, DEFAULT_PORT, &hints, &result);
    SOCKET ListenSocket = socket(result->ai_family, result->ai_socktype, result->ai_protocol);
    bind(ListenSocket, result->ai_addr, (int)result->ai_addrlen);
    freeaddrinfo(result);

    listen(ListenSocket, SOMAXCONN);
    Log(">>> СЕРВЕР ГОТОВИЙ (Порт " + std::string(DEFAULT_PORT) + ") <<<");
    Log("Робоча папка: " + fs::absolute(ROOT_DIR).string());

    // 3. Головний цикл
    while (true) {
        SOCKET ClientSocket = accept(ListenSocket, NULL, NULL);
        if (ClientSocket == INVALID_SOCKET) continue;

        Log("\n[Connect] Клієнт підключився.");

        // Отримання запиту
        RequestPacket req;
        int iResult = recv(ClientSocket, (char*)&req, sizeof(req), 0);

        if (iResult > 0) {
            std::string reqPath = req.path;
            std::string reqExt = req.extension;

            Log("Запит: Папка='" + reqPath + "', Тип='" + reqExt + "'");

            std::vector<FileInfoPacket> filesToSend;
            bool fromCache = false;

            // --- ЛОГІКА КЕШУВАННЯ ---
            auto now = std::chrono::steady_clock::now();
            // Час, що пройшов з минулого запиту (у секундах)
            auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - g_cache.timestamp).count();

            // Перевірка умов кешу: пройшло < 5 с ТА параметри збігаються
            if (elapsed < 5 && g_cache.pathKey == reqPath && g_cache.extKey == reqExt) {
                Log("[Cache] Використано кеш (запиту " + std::to_string(elapsed) + "с).");
                filesToSend = g_cache.data;
                fromCache = true;
            }
            else {
                Log("[Disk] Сканування диску...");
                // Реальне сканування
                filesToSend = ScanDirectory(reqPath, reqExt);

                // Оновлення кешу
                g_cache.timestamp = now;
                g_cache.pathKey = reqPath;
                g_cache.extKey = reqExt;
                g_cache.data = filesToSend;
            }
            // ------------------------

            // Відправка кількості файлів
            int count = (int)filesToSend.size();
            send(ClientSocket, (char*)&count, sizeof(count), 0);

            // Відправка самих файлів
            for (const auto& file : filesToSend) {
                send(ClientSocket, (char*)&file, sizeof(file), 0);
            }

            Log("[Done] Відправлено " + std::to_string(count) + " записів.");
        }

        closesocket(ClientSocket);
    }

    closesocket(ListenSocket);
    WSACleanup();
    return 0;
}