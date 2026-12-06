#include "sys.h"

#include <cerrno>
#include <stdexcept>
#include <termios.h>
#include <unistd.h>

bool CliInputIsTerminal()
{
    return isatty(STDIN_FILENO);
}

std::string ReadCliPassword()
{
    termios original{};
    if (tcgetattr(STDIN_FILENO, &original) != 0) throw std::runtime_error("无法读取终端设置");
    termios hidden = original;
    hidden.c_lflag &= ~(ECHO | ICANON | ISIG);
    hidden.c_cc[VMIN] = 1;
    hidden.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &hidden) != 0) throw std::runtime_error("无法关闭终端回显");
    struct Restore { termios mode; ~Restore() { tcsetattr(STDIN_FILENO, TCSANOW, &mode); } };
    const Restore restore{original};
    std::string password;
    for (;;)
    {
        unsigned char byte;
        const auto count = read(STDIN_FILENO, &byte, 1);
        if (count < 0 && errno == EINTR) continue;
        if (count != 1 || byte == 3 || byte == 4) throw std::runtime_error("密码输入已中止");
        if (byte == '\n' || byte == '\r') return password;
        if (byte == 8 || byte == 127)
        {
            if (!password.empty())
            {
                auto start = password.size() - 1;
                while (start && (static_cast<unsigned char>(password[start]) & 0xc0) == 0x80)
                    --start;
                password.resize(start);
            }
        }
        else password += static_cast<char>(byte);
        if (password.size() > 4096) throw std::runtime_error("密码过长");
    }
}
