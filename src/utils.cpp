#include "utils.h"
#include <iostream>
#include <fstream>
#include <filesystem>
#include <memory>
#include <map>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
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

    std::string base64Decode(const std::string &input)
    {
        std::string out;
        out.reserve(input.size() * 3 / 4);
        std::uint32_t buffer = 0;
        int bits = 0;
        for (unsigned char c : input)
        {
            int v;
            if (c >= 'A' && c <= 'Z')
                v = c - 'A';
            else if (c >= 'a' && c <= 'z')
                v = c - 'a' + 26;
            else if (c >= '0' && c <= '9')
                v = c - '0' + 52;
            else if (c == '+' || c == '-')
                v = 62;
            else if (c == '/' || c == '_')
                v = 63;
            else if (c == '=' || c == '\n' || c == '\r')
                continue;
            else
                throw std::invalid_argument("not base64");
            buffer = (buffer << 6) | static_cast<std::uint32_t>(v);
            bits += 6;
            if (bits >= 8)
            {
                bits -= 8;
                out.push_back(static_cast<char>((buffer >> bits) & 0xFF));
            }
        }
        return out;
    }

    std::string sha256Hex(const std::string &input)
    {
        static constexpr std::uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        std::uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
        const auto rotr = [](std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); };

        std::string message = input;
        const std::uint64_t length_bits = static_cast<std::uint64_t>(input.size()) * 8;
        message.push_back(static_cast<char>(0x80));
        while (message.size() % 64 != 56)
            message.push_back('\0');
        for (int i = 7; i >= 0; --i)
            message.push_back(static_cast<char>((length_bits >> (i * 8)) & 0xFF));

        for (size_t chunk = 0; chunk < message.size(); chunk += 64)
        {
            std::uint32_t w[64];
            for (int i = 0; i < 16; ++i)
                w[i] = (static_cast<std::uint32_t>(static_cast<unsigned char>(message[chunk + 4 * i])) << 24) |
                       (static_cast<std::uint32_t>(static_cast<unsigned char>(message[chunk + 4 * i + 1])) << 16) |
                       (static_cast<std::uint32_t>(static_cast<unsigned char>(message[chunk + 4 * i + 2])) << 8) |
                       static_cast<std::uint32_t>(static_cast<unsigned char>(message[chunk + 4 * i + 3]));
            for (int i = 16; i < 64; ++i)
            {
                const std::uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
                const std::uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
                w[i] = w[i - 16] + s0 + w[i - 7] + s1;
            }
            std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
            for (int i = 0; i < 64; ++i)
            {
                const std::uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
                const std::uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
                hh = g;
                g = f;
                f = e;
                e = d + t1;
                d = c;
                c = b;
                b = a;
                a = t1 + t2;
            }
            h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e, h[5] += f, h[6] += g, h[7] += hh;
        }
        char hex[65];
        for (int i = 0; i < 8; ++i)
            std::snprintf(hex + 8 * i, 9, "%08x", h[i]);
        return std::string(hex, 64);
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