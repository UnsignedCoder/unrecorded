#pragma once
#include <initializer_list>
#include <string>
#include <string_view>
#include <variant>

#include <nlohmann/json.hpp>

namespace unsignedhx::Nav {
    /** @brief One step in a path: an object key or an array index (negative counts from the end). */
    using Step = std::variant<std::string_view, int>;

    /**
     * @brief Safe navigation through InnerTube's deeply nested JSON.
     *
     * Returns nullptr instead of throwing when any step is missing or has the wrong type.
     * Parsers treat nullptr as "this field isn't here" and decide whether that's normal
     * (optional field) or drift (call ReportDrift).
     *
     * @code
     * const json* Title = Nav::Find(Item, {"flexColumns", 0, "musicResponsiveListItemFlexColumnRenderer", "text"});
     * @endcode
     */
    const nlohmann::json* Find(const nlohmann::json& Root, std::initializer_list<Step> Path);

    /** @brief String at Path, or Default if missing / not a string. */
    std::string String(const nlohmann::json& Root, std::initializer_list<Step> Path, std::string Default = {});

    /**
     * @brief Joined text of an InnerTube formatted string node: `{runs:[{text}...]}` or `{simpleText}`.
     * @param Node A text node (may be null).
     */
    std::string Text(const nlohmann::json* Node);

    /** @brief URL of the largest thumbnail in a `{thumbnails:[...]}`-bearing node, searching common wrappers. */
    std::string BestThumbnail(const nlohmann::json* Node);

    /** @brief The first (and usually only) key of a renderer wrapper, e.g. "musicShelfRenderer". */
    std::string_view RendererName(const nlohmann::json& Wrapper);

    /**
     * @brief Logs (once per process per Where) that an expected field was missing: the early warning that YTM changed.
     * @param Where Stable identifier, e.g. "ListItem.title".
     */
    void ReportDrift(std::string_view Where, std::string_view Detail = {});

    /** @brief "3:33" / "1:02:03" → seconds (0 if unparseable). */
    int ParseDuration(std::string_view Label);
} // namespace unsignedhx::Nav
