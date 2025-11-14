#pragma once
#include <array>
#include <iomanip>
#include <random>
#include <sstream>
#include <string>

class UUID
{
public:
    std::array<uint8_t, 16> data;

    // Generate random UUID v4
    static UUID generate()
    {
        UUID uuid{};
        std::random_device rd;
        std::mt19937_64 gen(rd());
        std::uniform_int_distribution<uint64_t> dis;

        // Fill with random bytes
        const auto p = reinterpret_cast<uint64_t *>(uuid.data.data());
        p[0] = dis(gen);
        p[1] = dis(gen);

        // Set version (4) and variant bits (RFC 4122)
        uuid.data[6] = (uuid.data[6] & 0x0F) | 0x40; // Version 4
        uuid.data[8] = (uuid.data[8] & 0x3F) | 0x80; // Variant 10xx

        return uuid;
    }

    // Convert to string: 'xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx'
    [[nodiscard]] std::string to_string() const
    {
        std::ostringstream oss;
        oss << std::hex << std::setfill('0');

        for (size_t i = 0; i < 16; ++i)
        {
            oss << std::setw(2) << static_cast<int>(data[i]);
            if (i == 3 || i == 5 || i == 7 || i == 9)
            {
                oss << '-';
            }
        }
        return oss.str();
    }

    // Convert to uppercase string
    [[nodiscard]] std::string to_upper_string() const
    {
        std::string s = to_string();
        for (char &c: s)
        {
            c = std::toupper(c);
        }
        return s;
    }
};
