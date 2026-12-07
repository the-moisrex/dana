// Created by moisrex on 12/7/26.

#pragma once

#include <string_view>

namespace dana {

    /**
     * Guess the programming language that the input text is in.
     *
     * A piped source file carries no fence and no path, so the fence-less input is
     * wrapped in one with a language guessed from its first lines. A guess of ""
     * leaves the content sniffers (`.csv.sample`) free to claim it.
     */
    [[nodiscard]] std::string_view guess_lang(std::string_view text) noexcept;

} // namespace dana
