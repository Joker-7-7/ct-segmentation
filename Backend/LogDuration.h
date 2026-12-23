#pragma once

#include <chrono>
#include <fstream>
#include <string>

class LogDuration
{
public:
    explicit LogDuration(const std::string& msg = " ") :
        message(msg + " : "),
        start(std::chrono::steady_clock::now()),
        file(name, std::ios::app)
    {
    }
    ~LogDuration()
    {
        const auto elapsed = std::chrono::steady_clock::now() - start;
        if (file.is_open())
        {
            const auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(elapsed);
            file << message << duration.count() << " ms " << std::endl;
        }
    }

private:
    std::string message;
    std::chrono::steady_clock::time_point start;
    std::string name = "log.txt";
    std::fstream file;
};
