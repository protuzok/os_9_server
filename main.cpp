#include <iostream>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <vector>
#include <string>
#include <filesystem> // C++17: Для роботи з файлами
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

// Основна функція сканування
std::vector<FileInfoPacket> ScanDirectory(const std::string& subPath, const std::string& extFilter) {
    std::vector<FileInfoPacket> results;

    // Формуємо повний шлях: ServerRoot + / + subPath
    fs::path fullPath = fs::path(ROOT_DIR) / subPath;

    // Перевірка, чи існує папка
    if (!fs::exists(fullPath) || !fs::is_directory(fullPath)) {
        std::cout << "[Info] Папка не знайдена: " << fullPath << "\n";
        return results; // Повертаємо пустий список
    }

    try {
        // Проходимо по всіх файлах у папці
        for (const auto& entry : fs::directory_iterator(fullPath)) {
            if (entry.is_regular_file()) {
                std::string fileName = entry.path().filename().string();
                std::string fileExt = entry.path().extension().string();

                // Фільтрація (якщо фільтр "*.*" або пустий - беремо все, інакше звіряємо розширення)
                bool match = (extFilter == "*.*" || extFilter.empty()) ? true : (fileExt == extFilter);

                if (match) {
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
        std::cout << "[Error] Помилка доступу до файлів: " << e.what() << "\n";
    }

    return results;
}

int main() {
    SetConsoleOutputCP(1251);

    // 1. Створення робочої директорії, якщо її немає
    if (!fs::exists(ROOT_DIR)) {
        fs::create_directory(ROOT_DIR);
        std::cout << "Створено папку '" << ROOT_DIR << "'. Покладіть туди файли для тесту.\n";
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
    std::cout << ">>> СЕРВЕР ГОТОВИЙ (Порт " << DEFAULT_PORT << ") <<<\n";
    std::cout << "Робоча папка: " << fs::absolute(ROOT_DIR) << "\n";

    // 3. Головний цикл
    while (true) {
        SOCKET ClientSocket = accept(ListenSocket, NULL, NULL);
        if (ClientSocket == INVALID_SOCKET) continue;

        std::cout << "\n[Connect] Клієнт підключився.\n";

        // Отримання запиту
        RequestPacket req;
        int iResult = recv(ClientSocket, (char*)&req, sizeof(req), 0);

        if (iResult > 0) {
            std::string reqPath = req.path;
            std::string reqExt = req.extension;

            std::cout << "Запит: Папка='" << reqPath << "', Тип='" << reqExt << "'\n";

            std::vector<FileInfoPacket> filesToSend;
            bool fromCache = false;

            // --- ЛОГІКА КЕШУВАННЯ ---
            auto now = std::chrono::steady_clock::now();
            // Час, що пройшов з минулого запиту (у секундах)
            auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - g_cache.timestamp).count();

            // Перевірка умов кешу: пройшло < 5 с ТА параметри збігаються
            if (elapsed < 5 && g_cache.pathKey == reqPath && g_cache.extKey == reqExt) {
                std::cout << "[Cache] Використано кеш (запиту " << elapsed << "с).\n";
                filesToSend = g_cache.data;
                fromCache = true;
            }
            else {
                std::cout << "[Disk] Сканування диску...\n";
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

            std::cout << "[Done] Відправлено " << count << " записів.\n";
        }

        closesocket(ClientSocket);
    }

    closesocket(ListenSocket);
    WSACleanup();
    return 0;
}