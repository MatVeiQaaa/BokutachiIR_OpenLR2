#pragma once

#include <LR2_customir_api.h>

#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

struct TachiPbsAuxillaryInfo
{
    // nullopt for answer with no scores
    std::optional<std::size_t> totalPlayers;
    bool shouldTryNextPage;
};
std::expected<TachiPbsAuxillaryInfo, std::string> ParseTachiPbs(std::string_view s, size_t notesTotal,
                                                                openlr2::IRRankResult& out);
