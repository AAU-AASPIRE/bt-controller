#pragma once

#include "exec/reading.h"

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

/// What an order on a line needs of an AAS repository, and no more: its line's resources, its product and what those and
/// its process name. A repository also holds every order and process there ever was, which a listing of all its submodels
/// carries along (23 Dec: 11 s of 572 submodels for the 160 an order needs).
namespace exec::reading
{
    struct Repository
    {
        std::function<std::vector<nlohmann::json>()> shells;                     // every shell, without its submodels
        std::function<std::optional<nlohmann::json>(const std::string &submodel_id)> submodel; // none: it holds no such; called from several threads
    };

    /// The environment an order for `product` on `line` is compiled and scheduled on: of the AASs `onLine` keeps, the line,
    /// the product, the instances `declared` for its roles (none declared: every resource of the line) and, from there on,
    /// every AAS that the process or a submodel read refers to. A hierarchy says what is on the line and is not followed:
    /// it would lead to all of it. An AAS is read with its Variables and mappings, since those refer to its capabilities
    /// and not the other way round; what the controller reads nothing of (how an asset is reached, its nameplate) is left
    /// out, by the last part of its id.
    Environment lineEnvironment(const Repository &repository, const Environment &process, const std::string &line,
                                const std::string &product,
                                const std::optional<std::map<std::string, std::vector<std::string>>> &declared = std::nullopt);
}
