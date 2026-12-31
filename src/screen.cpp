// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "screen.hpp"

#include <iostream>
#include <streambuf>

struct Screen::Lines : std::streambuf {
    explicit Lines(std::ostream& s) : stream(s), real(s.rdbuf(this)) {}
    ~Lines() override
    {
        if (!line.empty())
            put();
        stream.rdbuf(real);
        stream.flush();
    }

    std::ostream& stream;
    std::streambuf* real;
    std::string line;

    int overflow(int c) override
    {
        if (c == traits_type::eof())
            return 0;
        line += char(c);
        if (c == '\n')
            put();
        return c;
    }

    int sync() override { return real->pubsync(); }

    void put()
    {
        std::string out;
        for (size_t i = 0; i < line.size(); ++i) {
            const auto c = static_cast<unsigned char>(line[i]);
            const auto next = static_cast<unsigned char>(i + 1 < line.size() ? line[i + 1] : 0);
            if (c == 0xC2 && next >= 0x80 && next < 0xA0) // the same characters once more, in UTF-8
                out += '?', ++i;
            else if ((c < 0x20 && c != '\t' && c != '\n') || c == 0x7F)
                out += '?';
            else
                out += line[i];
        }
        // the runner skips white space in front, also that of other alphabets
        size_t at = 0;
        while (at < out.size() && (static_cast<unsigned char>(out[at]) <= ' ' || static_cast<unsigned char>(out[at]) >= 0x80))
            ++at;
        if (out.compare(at, 2, "::") == 0)
            out.insert(at + 1, " ");
        for (at = 0; (at = out.find("##[", at)) != out.npos; at += 4) // the old spelling, anywhere in a line
            out.insert(at + 2, " ");
        real->sputn(out.data(), std::streamsize(out.size()));
        line.clear();
    }
};

Screen::Screen() : out_(std::make_unique<Lines>(std::cout)), err_(std::make_unique<Lines>(std::cerr)) {}
Screen::~Screen() = default;

void Screen::command(const std::string& line)
{
    std::streambuf* to = std::cout.rdbuf();
    if (const auto* screen = dynamic_cast<Lines*>(to))
        to = screen->real;
    const std::string all = line + "\n";
    to->sputn(all.data(), std::streamsize(all.size()));
}
