#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <dirent.h>

#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>
#include <algorithm>
#include <cstdint>

// Закрытие сокета с проверкой результата.
bool closeSocket(int fd) {
    if (close(fd) == -1) {
        perror("close");
        return false;
    }
    std::cout << "Сокет закрыт, FD " << fd << " освобождён.\n";
    return true;
}

// Вывод открытых дескрипторов самого процесса (Linux).
bool printDescriptors(const char* title) {
    DIR* dir = opendir("/proc/self/fd");
    if (!dir) {
        perror("opendir");
        return false;
    }
    const int ownFd = dirfd(dir);
    if (ownFd == -1) {
        perror("dirfd");
        if (closedir(dir) == -1) perror("closedir");
        return false;
    }
    std::vector<int> descriptors;
    int readError = 0;
    for (;;) {
        errno = 0;
        dirent* entry = readdir(dir);
        if (!entry) {
            readError = errno;
            break;
        }
        int fd = -1;
        const char* end = entry->d_name + std::strlen(entry->d_name);
        auto parsed = std::from_chars(entry->d_name, end, fd);
        if (parsed.ec == std::errc{} && parsed.ptr == end && fd != ownFd)
            descriptors.push_back(fd);
    }
    if (readError != 0) {
        errno = readError;
        perror("readdir");
    }
    if (closedir(dir) == -1) {
        perror("closedir");
        return false;
    }
    if (readError != 0) return false;
    std::sort(descriptors.begin(), descriptors.end());
    std::cout << title << ":";
    for (int fd : descriptors) std::cout << ' ' << fd;
    std::cout << '\n';
    return true;
}

// Привязка второго TCP/UDP-сокета к тому же адресу при открытом первом.
bool checkRepeatedBind(int type, const sockaddr_in& address) {
    int second = socket(AF_INET, type, 0);
    if (second == -1) {
        perror("socket (второй)");
        return false;
    }
    std::cout << "Второй сокет: FD " << second << '\n';

    bool expected = false;
    if (bind(second, reinterpret_cast<const sockaddr*>(&address),
             sizeof(address)) == -1) {
        const int error = errno;
        if (error == EADDRINUSE) {
            std::cout << "Повторный bind: EADDRINUSE (порт уже занят) — ожидаемый результат.\n";
            expected = true;
        } else {
            errno = error;
            perror("bind (второй)");
        }
    } else {
        std::cerr << "Ошибка теста: повторный bind неожиданно успешен.\n";
    }
    const bool closed = closeSocket(second);
    return expected && closed;
}

bool printAddress(const sockaddr_in& address) {
    char ip[INET_ADDRSTRLEN]{};
    if (!inet_ntop(AF_INET, &address.sin_addr, ip, sizeof(ip))) {
        perror("inet_ntop");
        return false;
    }
    const auto* bytes = reinterpret_cast<const unsigned char*>(&address.sin_port);
    std::cout << "Адрес: " << ip << ':' << ntohs(address.sin_port) << '\n';
    std::printf("Порт в сетевом порядке (байты): %02X %02X\n",
                static_cast<unsigned>(bytes[0]), static_cast<unsigned>(bytes[1]));
    std::cout << "Порт после ntohs(): " << ntohs(address.sin_port) << '\n';
    return true;
}

bool run(int type, const std::string& ip, uint16_t port, bool bindEnabled,
         bool showDescriptors, bool repeatedBind) {
    // Инициализация структуры IPv4 и преобразование порта в Big-Endian.
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    const int conversion = inet_pton(AF_INET, ip.c_str(), &address.sin_addr);
    if (conversion != 1) {
        if (conversion == 0) std::cerr << "Неверный IPv4-адрес: " << ip << '\n';
        else perror("inet_pton");
        return false;
    }
    // Для среднего уровня явно используем INADDR_ANY.
    if (ip == "0.0.0.0") address.sin_addr.s_addr = htonl(INADDR_ANY);

    const int fd = socket(AF_INET, type, 0);
    if (fd == -1) {
        perror("socket");
        return false;
    }
    std::cout << "Сокет создан. FD: " << fd << '\n';
    std::cout << "Домен: AF_INET; тип: "
              << (type == SOCK_STREAM ? "SOCK_STREAM (TCP)" : "SOCK_DGRAM (UDP)") << '\n';
    bool ok = printAddress(address);

    if (ok && bindEnabled) {
        if (bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == -1) {
            const int error = errno;
            if (error == EADDRINUSE) std::cerr << "EADDRINUSE: порт уже занят.\n";
            errno = error;
            perror("bind");
            ok = false;
        } else {
            std::cout << "bind выполнен успешно.\n";
            // getsockname также учитывает случай, когда задан порт 0.
            socklen_t length = sizeof(address);
            if (getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) == -1) {
                perror("getsockname");
                ok = false;
            } else {
                ok = printAddress(address);
                if (ok && repeatedBind) ok = checkRepeatedBind(type, address);
            }
        }
    }

    if (showDescriptors && !printDescriptors("FD до close()")) ok = false;
    if (!closeSocket(fd)) ok = false;
    if (showDescriptors && !printDescriptors("FD после close()")) ok = false;
    return ok;
}

void usage(const char* program) {
    std::cerr << "Запуск:\n"
              << "  " << program << " --basic\n"
              << "  " << program << " --middle\n"
              << "  " << program << " AF_INET SOCK_STREAM|SOCK_DGRAM IP PORT [--bind]\n";
}

int main(int argc, char* argv[]) {
    // Базовый уровень варианта 3: TCP, 10.0.0.5:443, без bind.
    if (argc == 1 || (argc == 2 && std::string(argv[1]) == "--basic"))
        return run(SOCK_STREAM, "10.0.0.5", 443, false, false, false)
            ? EXIT_SUCCESS : EXIT_FAILURE;

    // Средний уровень: TCP, INADDR_ANY:3000 и список файловых дескрипторов.
    if (argc == 2 && std::string(argv[1]) == "--middle")
        return run(SOCK_STREAM, "0.0.0.0", 3000, true, true, false)
            ? EXIT_SUCCESS : EXIT_FAILURE;

    // Продвинутый уровень: аргументы и проверка повторного bind.
    if (argc != 5 && argc != 6) {
        usage(argv[0]);
        return EXIT_FAILURE;
    }
    if (std::string(argv[1]) != "AF_INET") {
        std::cerr << "Поддерживается только AF_INET.\n";
        return EXIT_FAILURE;
    }
    int type;
    const std::string typeArg = argv[2];
    if (typeArg == "SOCK_STREAM") type = SOCK_STREAM;
    else if (typeArg == "SOCK_DGRAM") type = SOCK_DGRAM;
    else {
        std::cerr << "Неверный тип сокета: " << typeArg << '\n';
        return EXIT_FAILURE;
    }

    unsigned port = 0;
    const char* end = argv[4] + std::strlen(argv[4]);
    auto parsed = std::from_chars(argv[4], end, port);
    if (parsed.ec != std::errc{} || parsed.ptr != end || port > 65535) {
        std::cerr << "Порт должен быть целым числом от 0 до 65535.\n";
        return EXIT_FAILURE;
    }
    const bool bindEnabled = argc == 6;
    if (bindEnabled && std::string(argv[5]) != "--bind") {
        usage(argv[0]);
        return EXIT_FAILURE;
    }
    return run(type, argv[3], static_cast<uint16_t>(port),
               bindEnabled, true, bindEnabled) ? EXIT_SUCCESS : EXIT_FAILURE;
}
