#include "utils.h"
#include <iostream>
#include <fstream>
#include <filesystem>
#include <memory>
#include <map>
#include <cstdint>
#include <cstdlib>
#include <uuid/uuid.h>
#include "http.h"
#include <fmt/chrono.h>
#include <chrono>
#include <cctype>
namespace fs = std::filesystem;

// ── Global utility functions ─────────────────────────────────────────

std::string envOrDefault(const char *name, const std::string &fallback)
{
    const char *value = std::getenv(name);
    if (value && value[0] != '\0')
    {
        return std::string(value);
    }
    return fallback;
}

std::string sanitizeToken(const std::string &input)
{
    if (input.empty())
    {
        return "run-unknown";
    }
    std::string out;
    out.reserve(input.size());
    for (unsigned char c : input)
    {
        if (std::isalnum(c) || c == '_' || c == '-' || c == '.')
        {
            out.push_back(static_cast<char>(c));
        }
        else
        {
            out.push_back('_');
        }
    }
    return out;
}

namespace bt_utils
{
    std::string getCurrentTimestampISO()
    {
        auto now = std::chrono::system_clock::now();
        auto time_point_ms = std::chrono::floor<std::chrono::milliseconds>(now);
        auto time_point_s = std::chrono::time_point_cast<std::chrono::seconds>(time_point_ms);
        auto fraction_ms = time_point_ms - time_point_s;
        return fmt::format("{:%Y-%m-%dT%H:%M:%S}.{:03}Z",
                           time_point_s,
                           fraction_ms.count());
    }
    int saveXmlToFile(const std::string &xml_content, const std::string &filename)
    {
        std::filesystem::path abs_path = std::filesystem::absolute(filename);
        std::cout << "Attempting to save to absolute path: " << abs_path << std::endl;

        std::ofstream file(filename);
        if (file.is_open())
        {
            file << xml_content;
            file.close();
            std::cout << "Successfully saved XML models to " << filename << std::endl;
            return 0;
        }
        else
        {
            std::cerr << "Failed to open file for writing: " << filename << std::endl;
            return 1;
        }
    }

    std::string base64urlEncode(const std::string &input)
    {
        static constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
        std::string out;
        out.reserve((input.size() + 2) / 3 * 4);
        std::uint32_t buffer = 0;
        int bits = 0;
        for (unsigned char c : input)
        {
            buffer = (buffer << 8) | c;
            bits += 8;
            while (bits >= 6)
            {
                bits -= 6;
                out.push_back(alphabet[(buffer >> bits) & 0x3F]);
            }
        }
        if (bits > 0)
            out.push_back(alphabet[(buffer << (6 - bits)) & 0x3F]);
        return out;
    }

    std::string generateUuid()
    {
        uuid_t uuid;
        char uuid_str[37];
        uuid_generate_random(uuid);
        uuid_unparse(uuid, uuid_str);
        return std::string(uuid_str);
    }
}


namespace BT
{
    // Define here instead
    StringView trim_string_view(StringView sv)
    {
        if (sv.empty())
        {
            return sv;
        }
        size_t first = 0;
        while (first < sv.size() && std::isspace(static_cast<unsigned char>(sv[first])))
        {
            ++first;
        }
        if (first == sv.size()) // All whitespace
        {
            return StringView(sv.data() + first, 0);
        }

        size_t last = sv.size() - 1;
        while (last > first && std::isspace(static_cast<unsigned char>(sv[last])))
        {
            --last;
        }
        return sv.substr(first, (last - first) + 1);
    }
}

namespace http_utils
{
    std::string fetchContentFromUrl(const std::string &url)
    {
        const auto response = http::get(url, std::chrono::seconds(30), {});
        if (!response.ok())
        {
            std::cerr << "Failed to fetch " << url << ": "
                      << (response.error.empty() ? "HTTP " + std::to_string(response.status) : response.error) << std::endl;
            return "";
        }
        return response.body;
    }
}