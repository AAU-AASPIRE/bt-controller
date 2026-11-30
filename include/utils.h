#pragma once
#include <string>
#include <algorithm>
#include <cctype>
#include <nlohmann/json.hpp>
#include <iostream>
#include <magic_enum/magic_enum.hpp>
#include <chrono>
#include <functional>
#include <iostream>
#include <fstream>
#include <filesystem>

#include <behaviortree_cpp/bt_factory.h>

/// Read an environment variable with a fallback default.
std::string envOrDefault(const char *name, const std::string &fallback);

/// Sanitize a string for use as a token / filename component.
std::string sanitizeToken(const std::string &input);

namespace PackML
{
    // Define the state machine states
    enum class State
    {
        IDLE,
        STARTING,
        EXECUTE,
        COMPLETING,
        COMPLETE,
        RESETTING,
        HOLDING,
        HELD,
        UNHOLDING,
        SUSPENDING,
        SUSPENDED,
        UNSUSPENDING,
        ABORTING,
        ABORTED,
        CLEARING,
        STOPPING,
        STOPPED,
    };
    inline std::string stateToString(State state)
    {
        return std::string(magic_enum::enum_name(state));
    }

    inline std::optional<State> stringToState(const std::string &str)
    {
        return magic_enum::enum_cast<State>(str);
    }
}

namespace str_utils
{
    inline std::string toLower(const std::string &s)
    {
        std::string result = s;
        std::transform(result.begin(), result.end(), result.begin(),
                       [](unsigned char c)
                       { return std::tolower(c); });
        return result;
    }

    inline bool equalsIgnoreCase(const std::string &a, const std::string &b)
    {
        return toLower(a) == toLower(b);
    }
}

namespace bt_utils
{
    /**
     * Saves a string to a file
     */
    std::string getCurrentTimestampISO();
    int saveXmlToFile(const std::string &xml_content, const std::string &filename);
    std::string generateUuid();
    /// Base64url without padding (RFC 4648, section 5): how the AAS API encodes identifiers in paths.
    std::string base64urlEncode(const std::string &input);
    /// Base64, standard or URL alphabet, padded or not (an AAS Blob's value); throws std::invalid_argument.
    std::string base64Decode(const std::string &input);
    /// SHA-256 of `input` in lowercase hex.
    std::string sha256Hex(const std::string &input);

}

namespace http_utils
{
    /// The body of a GET of `url`, or empty on failure.
    std::string fetchContentFromUrl(const std::string &url);
}

namespace BT
{
    // Declare only, don't define
    StringView trim_string_view(StringView sv);

    // Template must stay inline in header
    template <>
    inline nlohmann::json convertFromString<nlohmann::json>(StringView str_param)
    {
        StringView s = trim_string_view(str_param);
        if (s.size() >= 2 && s.front() == '\'' && s.back() == '\'')
        {
            StringView inner_content = s.substr(1, s.size() - 2);
            try
            {
                return nlohmann::json::parse(inner_content);
            }
            catch (const nlohmann::json::parse_error &e)
            {
                std::string error_message = "Failed to parse JSON from single-quoted string. Inner content: '";
                error_message.append(inner_content);
                error_message += "'. Details: ";
                error_message += e.what();
                throw RuntimeError(error_message);
            }
        }
        else
            throw RuntimeError(
                "Invalid Parameter format. Expected single-quoted json string like '\"{\\\"key\\\": \\\"value\\\"}\"'");
    }
};

