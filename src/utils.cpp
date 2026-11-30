#include "utils.h"
#include <iostream>
#include <fstream>
#include <filesystem>
#include <memory>
#include <map>
#include <cstdint>
#include <cstdlib>
#include <uuid/uuid.h>
#include <curl/curl.h>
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
    // CURL write callback
    static size_t WriteCallback(void *contents, size_t size, size_t nmemb, void *userp)
    {
        ((std::string *)userp)->append((char *)contents, size * nmemb);
        return size * nmemb;
    }

    std::string fetchContentFromUrl(const std::string &url)
    {
        std::cout << "Fetching content from: " << url << std::endl;

        CURL *curl = curl_easy_init();
        if (!curl)
        {
            std::cerr << "Failed to initialize CURL for content fetch" << std::endl;
            return "";
        }

        std::string content_buffer;
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &content_buffer);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

        CURLcode res = curl_easy_perform(curl);
        long response_code;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response_code);
        curl_easy_cleanup(curl);

        if (res != CURLE_OK)
        {
            std::cerr << "Failed to fetch content from URL: " << url
                      << ", CURL error: " << curl_easy_strerror(res) << std::endl;
            return "";
        }

        if (response_code != 200)
        {
            std::cerr << "Failed to fetch content from URL: " << url
                      << ", HTTP status: " << response_code << std::endl;
            return "";
        }

        if (content_buffer.empty())
        {
            std::cerr << "Empty response from URL: " << url << std::endl;
            return "";
        }

        std::cout << "Successfully fetched content from: " << url
                  << " (" << content_buffer.size() << " bytes)" << std::endl;

        return content_buffer;
    }
}