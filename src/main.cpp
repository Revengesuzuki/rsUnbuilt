// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include <iostream>
#include <string_view>

int main(int argc, char** argv)
{
    if (argc == 2 && std::string_view(argv[1]) == "--version") {
        std::cout << "rsunbuilt " RSU_VERSION "\n";
        return 0;
    }
    std::cerr << "rsunbuilt: record and report are not written yet, see PLAN.md\n";
    return 2;
}
