// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#pragma once
#include <map>
#include <string>
#include <string_view>
#include <vector>

// Small JSON reader and writer. Strings are kept as raw bytes.
struct Json {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool boolean = false;
    double number = 0;
    std::string str;
    std::vector<Json> items;
    std::map<std::string, Json> fields;

    const Json& operator[](const std::string& key) const;
    bool has(const std::string& key) const { return fields.count(key) != 0; }

    // Throws std::runtime_error with the byte offset of the problem.
    static Json parse(std::string_view text);
};

std::string json_quote(std::string_view s);
