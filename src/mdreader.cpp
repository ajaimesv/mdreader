#include <algorithm>
#include <cctype>
#include <clocale>
#include <codecvt>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <locale>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <ncursesw/curses.h>
#include "fkYAML/node.hpp"

namespace {

enum class line_kind {
    blank,
    heading,
    list_item,
    quote,
    code_fence,
    code,
    normal,
};

struct source_line {
    std::string text;
    line_kind kind;
    bool wrap;
};

struct visual_line {
    std::string text;
    line_kind kind;
};

struct heading_nav_entry {
    int level;
    std::string title;
    int line;
};

struct markdown_document {
    std::vector<std::string> body_lines;
    std::vector<heading_nav_entry> nav_entries;
};

struct color_role {
    int fg;
    int bg;
    int attr;
};

struct theme_definition {
    std::string key;
    std::string display_name;
    color_role base;
    color_role header;
    color_role rule;
    color_role status;
    color_role heading;
    color_role list;
    color_role quote;
    color_role code_fence;
    color_role code;
    color_role popup;
    color_role popup_selected;
};

enum color_pair_id {
    pair_base = 1,
    pair_header = 2,
    pair_rule = 3,
    pair_status = 4,
    pair_heading = 5,
    pair_list = 6,
    pair_quote = 7,
    pair_code_fence = 8,
    pair_code = 9,
    pair_popup = 10,
    pair_popup_selected = 11,
};

const std::string default_theme_key = "nord_dark";

std::string trim(const std::string &text) {
    std::size_t left = 0;
    while (left < text.size() && std::isspace(static_cast<unsigned char>(text[left])) != 0) {
        ++left;
    }

    std::size_t right = text.size();
    while (right > left && std::isspace(static_cast<unsigned char>(text[right - 1])) != 0) {
        --right;
    }

    return text.substr(left, right - left);
}

std::string to_lower_ascii(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return text;
}

std::string read_file_to_string(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("Unable to open markdown file: " + path);
    }

    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (!in.good() && !in.eof()) {
        throw std::runtime_error("Unable to read markdown file: " + path);
    }

    return buffer.str();
}

std::vector<std::string> split_lines_preserve_empty(const std::string &text) {
    std::vector<std::string> lines;
    std::istringstream stream(text);
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(line);
    }
    if (!text.empty() && text.back() == '\n') {
        lines.push_back("");
    }
    return lines;
}

bool looks_like_heading_line(const std::string &line, int *level_out, std::string *title_out) {
    std::string cleaned = trim(line);
    std::size_t hashes = 0;
    while (hashes < cleaned.size() && cleaned[hashes] == '#') {
        ++hashes;
    }
    if (hashes == 0 || hashes > 6 || hashes >= cleaned.size() || cleaned[hashes] != ' ') {
        return false;
    }
    if (level_out != nullptr) {
        *level_out = static_cast<int>(hashes);
    }
    if (title_out != nullptr) {
        *title_out = trim(cleaned.substr(hashes + 1));
    }
    return true;
}

std::vector<heading_nav_entry> extract_headings_from_body(const std::vector<std::string> &body_lines) {
    std::vector<heading_nav_entry> headings;
    bool in_code_block = false;
    for (std::size_t i = 0; i < body_lines.size(); ++i) {
        if (trim(body_lines[i]) == "```") {
            in_code_block = !in_code_block;
            continue;
        }
        if (in_code_block) {
            continue;
        }
        int level = 0;
        std::string title;
        if (!looks_like_heading_line(body_lines[i], &level, &title)) {
            continue;
        }
        if (title.empty()) {
            continue;
        }
        headings.push_back({level, title, static_cast<int>(i) + 1});
    }
    return headings;
}

std::vector<heading_nav_entry> parse_nav_entries_from_yaml(const std::string &yaml_text) {
    std::vector<heading_nav_entry> entries;
    fkyaml::node root = fkyaml::node::deserialize(yaml_text);
    if (!root.is_mapping() || !root.contains("headers")) {
        return entries;
    }

    const fkyaml::node &headers = root.at("headers");
    if (!headers.is_sequence()) {
        return entries;
    }

    for (const auto &item : headers.as_seq()) {
        if (!item.is_mapping()) {
            continue;
        }
        if (!item.contains("level") || !item.contains("title") || !item.contains("line")) {
            continue;
        }

        try {
            int level = item.at("level").template get_value<int>();
            int line = item.at("line").template get_value<int>();
            std::string title = item.at("title").template get_value<std::string>();
            if (level < 1 || level > 6 || line < 1 || trim(title).empty()) {
                continue;
            }
            entries.push_back({level, trim(title), line});
        } catch (...) {
            continue;
        }
    }

    return entries;
}

markdown_document parse_markdown_document(const std::string &text) {
    markdown_document doc;
    std::vector<std::string> lines = split_lines_preserve_empty(text);
    if (lines.empty()) {
        return doc;
    }

    std::size_t content_start = 0;
    if (!lines.empty() && trim(lines[0]) == "---") {
        std::size_t yaml_end = 1;
        bool found_end = false;
        for (; yaml_end < lines.size(); ++yaml_end) {
            if (trim(lines[yaml_end]) == "---") {
                found_end = true;
                break;
            }
        }

        if (found_end) {
            std::ostringstream yaml_stream;
            for (std::size_t i = 1; i < yaml_end; ++i) {
                yaml_stream << lines[i] << "\n";
            }
            try {
                doc.nav_entries = parse_nav_entries_from_yaml(yaml_stream.str());
            } catch (...) {
            }
            content_start = yaml_end + 1;
        }
    }

    doc.body_lines.assign(lines.begin() + static_cast<std::ptrdiff_t>(content_start), lines.end());
    if (doc.nav_entries.empty()) {
        doc.nav_entries = extract_headings_from_body(doc.body_lines);
    }
    return doc;
}

std::string infer_title(const std::vector<std::string> &lines, const std::string &fallback) {
    for (const std::string &line : lines) {
        std::string cleaned = trim(line);
        if (cleaned.empty()) {
            continue;
        }

        std::size_t hashes = 0;
        while (hashes < cleaned.size() && cleaned[hashes] == '#') {
            ++hashes;
        }
        if (hashes > 0 && hashes < cleaned.size() && cleaned[hashes] == ' ') {
            return trim(cleaned.substr(hashes + 1));
        }

        return fallback;
    }
    return fallback;
}

int char_display_width(const std::wstring &wtext) {
    int width = 0;
    for (wchar_t wc : wtext) {
        int cw = wcwidth(wc);
        width += (cw > 0) ? cw : 1;
    }
    return width;
}

std::vector<std::string> wrap_utf8_line(const std::string &input, int max_width) {
    std::vector<std::string> lines;
    if (max_width <= 0) {
        lines.push_back("");
        return lines;
    }

    std::wstring_convert<std::codecvt_utf8<wchar_t>> converter;
    std::wstring winput;
    try {
        winput = converter.from_bytes(input);
    } catch (...) {
        lines.push_back(input);
        return lines;
    }

    std::wstring current;
    int current_width = 0;
    std::wistringstream wstream(winput);
    std::wstring word;

    while (wstream >> word) {
        int word_width = char_display_width(word);
        if (current.empty()) {
            if (word_width <= max_width) {
                current = word;
                current_width = word_width;
            } else {
                std::wstring chunk;
                int chunk_width = 0;
                for (wchar_t wc : word) {
                    int wc_w = wcwidth(wc);
                    if (wc_w <= 0) {
                        wc_w = 1;
                    }
                    if (chunk_width + wc_w > max_width && !chunk.empty()) {
                        lines.push_back(converter.to_bytes(chunk));
                        chunk.clear();
                        chunk_width = 0;
                    }
                    chunk.push_back(wc);
                    chunk_width += wc_w;
                }
                if (!chunk.empty()) {
                    current = chunk;
                    current_width = chunk_width;
                }
            }
            continue;
        }

        int with_space = current_width + 1 + word_width;
        if (with_space <= max_width) {
            current.push_back(L' ');
            current += word;
            current_width = with_space;
            continue;
        }

        lines.push_back(converter.to_bytes(current));
        current.clear();
        current_width = 0;

        if (word_width <= max_width) {
            current = word;
            current_width = word_width;
            continue;
        }

        std::wstring chunk;
        int chunk_width = 0;
        for (wchar_t wc : word) {
            int wc_w = wcwidth(wc);
            if (wc_w <= 0) {
                wc_w = 1;
            }
            if (chunk_width + wc_w > max_width && !chunk.empty()) {
                lines.push_back(converter.to_bytes(chunk));
                chunk.clear();
                chunk_width = 0;
            }
            chunk.push_back(wc);
            chunk_width += wc_w;
        }
        current = chunk;
        current_width = chunk_width;
    }

    if (!current.empty()) {
        lines.push_back(converter.to_bytes(current));
    }
    if (lines.empty()) {
        lines.push_back("");
    }

    return lines;
}

std::string truncate_to_width_utf8(const std::string &input, int max_width) {
    if (max_width <= 0) {
        return "";
    }

    std::wstring_convert<std::codecvt_utf8<wchar_t>> converter;
    std::wstring winput;
    try {
        winput = converter.from_bytes(input);
    } catch (...) {
        return input.substr(0, static_cast<std::size_t>(max_width));
    }

    std::wstring out;
    int width = 0;
    for (wchar_t wc : winput) {
        int wc_w = wcwidth(wc);
        if (wc_w <= 0) {
            wc_w = 1;
        }
        if (width + wc_w > max_width) {
            break;
        }
        out.push_back(wc);
        width += wc_w;
    }

    return converter.to_bytes(out);
}

std::vector<theme_definition> build_themes() {
    return {
        {
            "adwaita_dark",
            "Adwaita Dark",
            {252, 236, 0},
            {75, 236, A_BOLD},
            {75, 236, 0},
            {252, 238, 0},
            {81, 236, A_BOLD},
            {108, 236, 0},
            {109, 236, 0},
            {110, 236, A_BOLD},
            {252, 237, 0},
            {252, 238, 0},
            {236, 75, A_BOLD},
        },
        {
            "after_glow",
            "After Glow",
            {252, 235, 0},
            {214, 235, A_BOLD},
            {214, 235, 0},
            {252, 237, 0},
            {178, 235, A_BOLD},
            {142, 235, 0},
            {109, 235, 0},
            {208, 235, A_BOLD},
            {252, 236, 0},
            {252, 237, 0},
            {235, 214, A_BOLD},
        },
        {
            "argonaut",
            "Argonaut",
            {252, 235, 0},
            {81, 235, A_BOLD},
            {81, 235, 0},
            {252, 237, 0},
            {45, 235, A_BOLD},
            {115, 235, 0},
            {159, 235, 0},
            {208, 235, A_BOLD},
            {252, 236, 0},
            {252, 237, 0},
            {235, 81, A_BOLD},
        },
        {
            "black_perl",
            "Black Perl",
            {253, 235, 0},
            {45, 235, A_BOLD},
            {45, 235, 0},
            {253, 237, 0},
            {51, 235, A_BOLD},
            {117, 235, 0},
            {81, 235, 0},
            {220, 235, A_BOLD},
            {253, 236, 0},
            {253, 237, 0},
            {235, 45, A_BOLD},
        },
        {
            "black_metal",
            "Black Metal",
            {252, 16, 0},
            {250, 16, A_BOLD},
            {250, 16, 0},
            {252, 18, 0},
            {245, 16, A_BOLD},
            {243, 16, 0},
            {241, 16, 0},
            {248, 16, A_BOLD},
            {252, 17, 0},
            {252, 18, 0},
            {16, 250, A_BOLD},
        },
        {
            "black_metal_bathory",
            "Black Metal Bathory",
            {252, 52, 0},
            {167, 52, A_BOLD},
            {167, 52, 0},
            {252, 53, 0},
            {203, 52, A_BOLD},
            {109, 52, 0},
            {95, 52, 0},
            {181, 52, A_BOLD},
            {252, 54, 0},
            {252, 53, 0},
            {52, 167, A_BOLD},
        },
        {
            "catppuccin_latte_lavender",
            "Catppuccin Latte Lavender",
            {237, 254, 0},
            {177, 254, A_BOLD},
            {177, 254, 0},
            {237, 255, 0},
            {141, 254, A_BOLD},
            {71, 254, 0},
            {67, 254, 0},
            {171, 254, A_BOLD},
            {237, 253, 0},
            {237, 255, 0},
            {254, 177, A_BOLD},
        },
        {
            "catpuccin_machiato_lavander",
            "Catpuccin Machiato Lavander",
            {252, 236, 0},
            {183, 236, A_BOLD},
            {183, 236, 0},
            {252, 238, 0},
            {183, 236, A_BOLD},
            {116, 236, 0},
            {110, 236, 0},
            {175, 236, A_BOLD},
            {223, 237, 0},
            {252, 238, 0},
            {236, 183, A_BOLD},
        },
        {
            "dracula",
            "Dracula",
            {253, 236, 0},
            {117, 236, A_BOLD},
            {117, 236, 0},
            {253, 238, 0},
            {111, 236, A_BOLD},
            {84, 236, 0},
            {222, 236, 0},
            {177, 236, A_BOLD},
            {253, 237, 0},
            {253, 238, 0},
            {236, 117, A_BOLD},
        },
        {
            "ever_forest",
            "Ever Forest",
            {252, 236, 0},
            {108, 236, A_BOLD},
            {108, 236, 0},
            {252, 238, 0},
            {143, 236, A_BOLD},
            {107, 236, 0},
            {109, 236, 0},
            {215, 236, A_BOLD},
            {252, 237, 0},
            {252, 238, 0},
            {236, 108, A_BOLD},
        },
        {
            "everforest_light_med",
            "Everforest Light Med",
            {236, 253, 0},
            {107, 253, A_BOLD},
            {107, 253, 0},
            {236, 188, 0},
            {100, 253, A_BOLD},
            {143, 253, 0},
            {66, 253, 0},
            {173, 253, A_BOLD},
            {236, 223, 0},
            {236, 188, 0},
            {253, 107, A_BOLD},
        },
        {
            "everforest_medium",
            "Everforest Medium",
            {252, 236, 0},
            {108, 236, A_BOLD},
            {108, 236, 0},
            {252, 238, 0},
            {149, 236, A_BOLD},
            {107, 236, 0},
            {109, 236, 0},
            {215, 236, A_BOLD},
            {252, 237, 0},
            {252, 238, 0},
            {236, 108, A_BOLD},
        },
        {
            "fedora_light",
            "Fedora Light",
            {18, 254, 0},
            {27, 254, A_BOLD},
            {27, 254, 0},
            {18, 255, 0},
            {25, 254, A_BOLD},
            {28, 254, 0},
            {61, 254, 0},
            {173, 254, A_BOLD},
            {18, 253, 0},
            {18, 255, 0},
            {254, 27, A_BOLD},
        },
        {
            "gruvbox_dark",
            "Gruvbox Dark",
            {223, 235, 0},
            {214, 235, A_BOLD},
            {214, 235, 0},
            {223, 237, 0},
            {178, 235, A_BOLD},
            {142, 235, 0},
            {109, 235, 0},
            {208, 235, A_BOLD},
            {223, 236, 0},
            {223, 237, 0},
            {235, 214, A_BOLD},
        },
        {
            "gruvbox_light",
            "Gruvbox Light",
            {237, 223, 0},
            {166, 223, A_BOLD},
            {166, 223, 0},
            {237, 250, 0},
            {130, 223, A_BOLD},
            {100, 223, 0},
            {66, 223, 0},
            {172, 223, A_BOLD},
            {237, 224, 0},
            {237, 250, 0},
            {223, 166, A_BOLD},
        },
        {
            "material_ocean",
            "Material Ocean",
            {252, 236, 0},
            {81, 236, A_BOLD},
            {81, 236, 0},
            {252, 238, 0},
            {111, 236, A_BOLD},
            {149, 236, 0},
            {110, 236, 0},
            {117, 236, A_BOLD},
            {252, 237, 0},
            {252, 238, 0},
            {236, 81, A_BOLD},
        },
        {
            "milk",
            "Milk",
            {16, 255, 0},
            {24, 255, A_BOLD},
            {244, 255, 0},
            {16, 252, 0},
            {18, 255, A_BOLD},
            {22, 255, 0},
            {60, 255, 0},
            {130, 255, A_BOLD},
            {237, 255, 0},
            {16, 252, 0},
            {255, 24, A_BOLD},
        },
        {
            "newspaper",
            "Newspaper",
            {16, 255, 0},
            {16, 252, A_BOLD},
            {244, 255, 0},
            {16, 252, 0},
            {18, 255, A_BOLD},
            {22, 255, 0},
            {60, 255, 0},
            {94, 255, A_BOLD},
            {237, 255, 0},
            {16, 252, 0},
            {255, 16, A_BOLD},
        },
        {
            "monokai_classic",
            "Monokai Classic",
            {252, 234, 0},
            {81, 234, A_BOLD},
            {81, 234, 0},
            {252, 236, 0},
            {220, 234, A_BOLD},
            {148, 234, 0},
            {117, 234, 0},
            {214, 234, A_BOLD},
            {252, 235, 0},
            {252, 236, 0},
            {234, 81, A_BOLD},
        },
        {
            "neobones_dark",
            "Neobones Dark",
            {251, 236, 0},
            {109, 236, A_BOLD},
            {109, 236, 0},
            {251, 238, 0},
            {66, 236, A_BOLD},
            {142, 236, 0},
            {108, 236, 0},
            {173, 236, A_BOLD},
            {251, 237, 0},
            {251, 238, 0},
            {236, 109, A_BOLD},
        },
        {
            "nord_dark",
            "Nord Dark",
            {252, 236, 0},
            {110, 236, A_BOLD},
            {110, 236, 0},
            {252, 238, 0},
            {81, 236, A_BOLD},
            {109, 236, 0},
            {116, 236, 0},
            {109, 236, A_BOLD},
            {252, 237, 0},
            {252, 238, 0},
            {236, 110, A_BOLD},
        },
        {
            "nord_light",
            "Nord Light",
            {237, 255, 0},
            {24, 255, A_BOLD},
            {24, 255, 0},
            {237, 250, 0},
            {25, 255, A_BOLD},
            {66, 255, 0},
            {61, 255, 0},
            {31, 255, A_BOLD},
            {237, 252, 0},
            {237, 250, 0},
            {255, 24, A_BOLD},
        },
        {
            "ocean_dark",
            "Ocean Dark",
            {252, 236, 0},
            {117, 236, A_BOLD},
            {117, 236, 0},
            {252, 238, 0},
            {81, 236, A_BOLD},
            {109, 236, 0},
            {74, 236, 0},
            {111, 236, A_BOLD},
            {252, 237, 0},
            {252, 238, 0},
            {236, 117, A_BOLD},
        },
        {
            "one_light",
            "One Light",
            {237, 254, 0},
            {27, 254, A_BOLD},
            {27, 254, 0},
            {237, 255, 0},
            {25, 254, A_BOLD},
            {28, 254, 0},
            {61, 254, 0},
            {173, 254, A_BOLD},
            {237, 252, 0},
            {237, 255, 0},
            {254, 27, A_BOLD},
        },
        {
            "popping_and_locking",
            "Popping and Locking",
            {252, 17, 0},
            {226, 17, A_BOLD},
            {226, 17, 0},
            {252, 18, 0},
            {45, 17, A_BOLD},
            {82, 17, 0},
            {201, 17, 0},
            {220, 17, A_BOLD},
            {252, 19, 0},
            {252, 18, 0},
            {17, 226, A_BOLD},
        },
        {
            "rose_pine_dawn",
            "Rose Pine Dawn",
            {52, 255, 0},
            {60, 255, A_BOLD},
            {60, 255, 0},
            {52, 253, 0},
            {96, 255, A_BOLD},
            {65, 255, 0},
            {95, 255, 0},
            {131, 255, A_BOLD},
            {52, 252, 0},
            {52, 253, 0},
            {255, 60, A_BOLD},
        },
        {
            "rose_pine",
            "Rose-Pine",
            {252, 236, 0},
            {175, 236, A_BOLD},
            {175, 236, 0},
            {252, 238, 0},
            {182, 236, A_BOLD},
            {109, 236, 0},
            {110, 236, 0},
            {181, 236, A_BOLD},
            {252, 237, 0},
            {252, 238, 0},
            {236, 175, A_BOLD},
        },
        {
            "solarized_dark",
            "Solarized Dark",
            {244, 234, 0},
            {136, 234, A_BOLD},
            {136, 234, 0},
            {244, 236, 0},
            {166, 234, A_BOLD},
            {64, 234, 0},
            {37, 234, 0},
            {136, 234, A_BOLD},
            {244, 235, 0},
            {244, 236, 0},
            {234, 136, A_BOLD},
        },
        {
            "solarized_light",
            "Solarized Light",
            {241, 230, 0},
            {33, 230, A_BOLD},
            {33, 230, 0},
            {241, 187, 0},
            {36, 230, A_BOLD},
            {64, 230, 0},
            {37, 230, 0},
            {136, 230, A_BOLD},
            {241, 187, 0},
            {241, 187, 0},
            {230, 33, A_BOLD},
        },
        {
            "terafox",
            "Terafox",
            {252, 235, 0},
            {117, 235, A_BOLD},
            {117, 235, 0},
            {252, 237, 0},
            {214, 235, A_BOLD},
            {108, 235, 0},
            {81, 235, 0},
            {175, 235, A_BOLD},
            {252, 236, 0},
            {252, 237, 0},
            {235, 117, A_BOLD},
        },
        {
            "terminal",
            "Terminal",
            {235, 0, 0},
            {235, 0, A_BOLD},
            {235, 0, 0},
            {235, 0, 0},
            {235, 0, A_BOLD},
            {235, 0, 0},
            {235, 0, 0},
            {235, 0, A_BOLD},
            {235, 0, 0},
            {235, 0, 0},
            {235, 0, A_BOLD},
        },
        {
            "tokyonight",
            "Tokyonight",
            {252, 236, 0},
            {111, 236, A_BOLD},
            {111, 236, 0},
            {252, 238, 0},
            {117, 236, A_BOLD},
            {149, 236, 0},
            {110, 236, 0},
            {183, 236, A_BOLD},
            {252, 237, 0},
            {252, 238, 0},
            {236, 111, A_BOLD},
        },
        {
            "true_cobaltim",
            "True Cobaltim",
            {252, 17, 0},
            {159, 17, A_BOLD},
            {159, 17, 0},
            {252, 18, 0},
            {45, 17, A_BOLD},
            {81, 17, 0},
            {159, 17, 0},
            {177, 17, A_BOLD},
            {252, 19, 0},
            {252, 18, 0},
            {17, 159, A_BOLD},
        },
        {
            "traffic",
            "Traffic",
            {252, 235, 0},
            {196, 235, A_BOLD},
            {196, 235, 0},
            {252, 237, 0},
            {226, 235, A_BOLD},
            {46, 235, 0},
            {220, 235, 0},
            {208, 235, A_BOLD},
            {252, 236, 0},
            {252, 237, 0},
            {235, 196, A_BOLD},
        },
        {
            "ubuntu_light",
            "Ubuntu Light",
            {52, 255, 0},
            {166, 255, A_BOLD},
            {166, 255, 0},
            {52, 223, 0},
            {130, 255, A_BOLD},
            {64, 255, 0},
            {60, 255, 0},
            {208, 255, A_BOLD},
            {52, 224, 0},
            {52, 223, 0},
            {255, 166, A_BOLD},
        },
        {
            "vague",
            "Vague",
            {252, 236, 0},
            {146, 236, A_BOLD},
            {146, 236, 0},
            {252, 238, 0},
            {181, 236, A_BOLD},
            {109, 236, 0},
            {110, 236, 0},
            {175, 236, A_BOLD},
            {252, 237, 0},
            {252, 238, 0},
            {236, 146, A_BOLD},
        },
    };
}

std::string get_home_dir() {
    const char *home = std::getenv("HOME");
    if (home == nullptr || *home == '\0') {
        return ".";
    }
    return home;
}

std::string config_file_path() {
    return get_home_dir() + "/.config/mdreader/config.toml";
}

std::string unquote(const std::string &text) {
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
        return text.substr(1, text.size() - 2);
    }
    return text;
}

std::string load_theme_key_from_config() {
    std::ifstream in(config_file_path());
    if (!in) {
        return default_theme_key;
    }

    std::string line;
    while (std::getline(in, line)) {
        std::string cleaned = trim(line);
        if (cleaned.empty() || cleaned[0] == '#') {
            continue;
        }
        std::size_t eq = cleaned.find('=');
        if (eq == std::string::npos) {
            continue;
        }

        std::string key = trim(cleaned.substr(0, eq));
        std::string value = trim(cleaned.substr(eq + 1));
        if (key == "theme") {
            return unquote(value);
        }
    }

    return default_theme_key;
}

void save_theme_key_to_config(const std::string &theme_key) {
    const std::string path = config_file_path();
    std::filesystem::path dir = std::filesystem::path(path).parent_path();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        throw std::runtime_error("Unable to create config directory: " + dir.string());
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        throw std::runtime_error("Unable to write config file: " + path);
    }

    out << "theme = \"" << theme_key << "\"\n";
}

int find_theme_index(const std::vector<theme_definition> &themes, const std::string &key) {
    for (std::size_t i = 0; i < themes.size(); ++i) {
        if (themes[i].key == key) {
            return static_cast<int>(i);
        }
    }
    return 0;
}

int clamp_color(int color_value) {
    if (color_value < 0) {
        return -1;
    }
    if (COLORS <= 0) {
        return color_value;
    }
    if (color_value < COLORS) {
        return color_value;
    }
    if (color_value >= 16) {
        return color_value % COLORS;
    }
    return std::min(color_value, COLORS - 1);
}

void init_pair_safe(short pair_id, int fg, int bg) {
    short safe_fg = static_cast<short>(clamp_color(fg));
    short safe_bg = static_cast<short>(clamp_color(bg));
    init_pair(pair_id, safe_fg, safe_bg);
}

void apply_theme_colors(const theme_definition &theme) {
    if (!has_colors()) {
        return;
    }

    init_pair_safe(pair_base, theme.base.fg, theme.base.bg);
    init_pair_safe(pair_header, theme.header.fg, theme.header.bg);
    init_pair_safe(pair_rule, theme.rule.fg, theme.rule.bg);
    init_pair_safe(pair_status, theme.status.fg, theme.status.bg);
    init_pair_safe(pair_heading, theme.heading.fg, theme.heading.bg);
    init_pair_safe(pair_list, theme.list.fg, theme.list.bg);
    init_pair_safe(pair_quote, theme.quote.fg, theme.quote.bg);
    init_pair_safe(pair_code_fence, theme.code_fence.fg, theme.code_fence.bg);
    init_pair_safe(pair_code, theme.code.fg, theme.code.bg);
    init_pair_safe(pair_popup, theme.popup.fg, theme.popup.bg);
    init_pair_safe(pair_popup_selected, theme.popup_selected.fg, theme.popup_selected.bg);

    bkgd(COLOR_PAIR(pair_base));
}

int pair_for_line_kind(line_kind kind) {
    switch (kind) {
    case line_kind::heading:
        return pair_heading;
    case line_kind::list_item:
        return pair_list;
    case line_kind::quote:
        return pair_quote;
    case line_kind::code_fence:
        return pair_code_fence;
    case line_kind::code:
        return pair_code;
    case line_kind::blank:
    case line_kind::normal:
    default:
        return pair_base;
    }
}

int attr_for_line_kind(line_kind kind, const theme_definition &theme) {
    switch (kind) {
    case line_kind::heading:
        return theme.heading.attr;
    case line_kind::list_item:
        return theme.list.attr;
    case line_kind::quote:
        return theme.quote.attr;
    case line_kind::code_fence:
        return theme.code_fence.attr;
    case line_kind::code:
        return theme.code.attr;
    case line_kind::blank:
    case line_kind::normal:
    default:
        return theme.base.attr;
    }
}

line_kind classify_markdown_line(const std::string &line, bool in_code_block) {
    std::string cleaned = trim(line);
    if (cleaned.empty()) {
        return line_kind::blank;
    }
    if (cleaned == "```") {
        return line_kind::code_fence;
    }
    if (in_code_block) {
        return line_kind::code;
    }

    std::size_t hashes = 0;
    while (hashes < cleaned.size() && cleaned[hashes] == '#') {
        ++hashes;
    }
    if (hashes > 0 && hashes < cleaned.size() && cleaned[hashes] == ' ') {
        return line_kind::heading;
    }

    if (cleaned.rfind("- ", 0) == 0 || cleaned.rfind("* ", 0) == 0) {
        return line_kind::list_item;
    }

    if (cleaned.rfind(">", 0) == 0) {
        return line_kind::quote;
    }

    return line_kind::normal;
}

std::vector<source_line> build_source_lines(const std::vector<std::string> &raw_lines) {
    std::vector<source_line> lines;
    lines.reserve(raw_lines.size());

    bool in_code_block = false;
    for (const std::string &text : raw_lines) {
        line_kind kind = classify_markdown_line(text, in_code_block);
        bool wrap = !(kind == line_kind::blank || kind == line_kind::code || kind == line_kind::code_fence);
        lines.push_back({text, kind, wrap});

        if (kind == line_kind::code_fence) {
            in_code_block = !in_code_block;
        }
    }

    return lines;
}

std::vector<visual_line> build_wrapped_content(const std::vector<source_line> &source_lines,
                                               int content_width,
                                               std::vector<int> *raw_to_visual) {
    std::vector<visual_line> wrapped;
    if (raw_to_visual != nullptr) {
        raw_to_visual->assign(source_lines.size(), 0);
    }

    for (std::size_t i = 0; i < source_lines.size(); ++i) {
        const auto &line = source_lines[i];
        if (raw_to_visual != nullptr) {
            (*raw_to_visual)[i] = static_cast<int>(wrapped.size());
        }

        if (line.wrap) {
            std::vector<std::string> chunks = wrap_utf8_line(line.text, content_width);
            for (const auto &chunk : chunks) {
                wrapped.push_back({chunk, line.kind});
            }
        } else {
            wrapped.push_back({line.text, line.kind});
        }
    }
    return wrapped;
}

int italic_attr_value() {
#ifdef A_ITALIC
    return A_ITALIC;
#else
    return A_DIM;
#endif
}

struct styled_segment {
    std::string text;
    int attr;
};

bool has_closing_marker_with_content(const std::string &text,
                                     std::size_t start,
                                     const std::string &marker) {
    std::size_t marker_len = marker.size();
    if (marker_len == 0 || start >= text.size()) {
        return false;
    }

    std::size_t i = start;
    while (i < text.size()) {
        if (text[i] == '\\' && i + 1 < text.size()) {
            i += 2;
            continue;
        }

        bool match = false;
        if (marker_len == 2) {
            match = (i + 1 < text.size() && text[i] == '*' && text[i + 1] == '*');
        } else if (marker_len == 1) {
            match = (text[i] == '*');
        }

        if (match) {
            bool has_content = false;
            for (std::size_t j = start; j < i; ++j) {
                if (std::isspace(static_cast<unsigned char>(text[j])) == 0) {
                    has_content = true;
                    break;
                }
            }
            return has_content;
        }

        ++i;
    }

    return false;
}

std::vector<styled_segment> parse_inline_markdown_styles(const std::string &text, int base_attr) {
    std::vector<styled_segment> segments;
    bool bold = false;
    bool italic = false;

    auto current_attr = [&]() {
        int attr = base_attr;
        if (bold) {
            attr |= A_BOLD;
        }
        if (italic) {
            attr |= italic_attr_value();
        }
        return attr;
    };

    auto append_char = [&](char ch) {
        int attr = current_attr();
        if (!segments.empty() && segments.back().attr == attr) {
            segments.back().text.push_back(ch);
        } else {
            segments.push_back({std::string(1, ch), attr});
        }
    };

    std::size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '\\' && i + 1 < text.size() &&
            (text[i + 1] == '*' || text[i + 1] == '\\')) {
            append_char(text[i + 1]);
            i += 2;
            continue;
        }
        if (i + 1 < text.size() && text[i] == '*' && text[i + 1] == '*') {
            if (!bold && !has_closing_marker_with_content(text, i + 2, "**")) {
                append_char('*');
                append_char('*');
                i += 2;
                continue;
            }
            bold = !bold;
            i += 2;
            continue;
        }
        if (text[i] == '*') {
            if (!italic && !has_closing_marker_with_content(text, i + 1, "*")) {
                append_char('*');
                ++i;
                continue;
            }
            italic = !italic;
            ++i;
            continue;
        }
        append_char(text[i]);
        ++i;
    }

    return segments;
}

bool supports_inline_markdown_styles(const visual_line &line) {
    if (line.kind == line_kind::code || line.kind == line_kind::code_fence) {
        return false;
    }
    std::string cleaned = trim(line.text);
    if (!cleaned.empty() && cleaned[0] == '|') {
        return false;
    }
    return true;
}

std::string plain_text_from_inline_markdown(const std::string &text) {
    std::string plain;
    bool bold = false;
    bool italic = false;

    std::size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '\\' && i + 1 < text.size() &&
            (text[i + 1] == '*' || text[i + 1] == '\\')) {
            plain.push_back(text[i + 1]);
            i += 2;
            continue;
        }
        if (i + 1 < text.size() && text[i] == '*' && text[i + 1] == '*') {
            if (!bold && !has_closing_marker_with_content(text, i + 2, "**")) {
                plain.push_back('*');
                plain.push_back('*');
                i += 2;
                continue;
            }
            bold = !bold;
            i += 2;
            continue;
        }
        if (text[i] == '*') {
            if (!italic && !has_closing_marker_with_content(text, i + 1, "*")) {
                plain.push_back('*');
                ++i;
                continue;
            }
            italic = !italic;
            ++i;
            continue;
        }
        plain.push_back(text[i]);
        ++i;
    }

    (void)bold;
    (void)italic;
    return plain;
}

std::vector<int> build_search_matches(const std::vector<visual_line> &wrapped_lines,
                                      const std::string &query) {
    std::vector<int> matches;
    std::string query_lower = to_lower_ascii(query);
    if (query_lower.empty()) {
        return matches;
    }

    for (std::size_t i = 0; i < wrapped_lines.size(); ++i) {
        bool style_inline = supports_inline_markdown_styles(wrapped_lines[i]);
        std::string hay = to_lower_ascii(style_inline
                                             ? plain_text_from_inline_markdown(wrapped_lines[i].text)
                                             : wrapped_lines[i].text);
        if (hay.find(query_lower) != std::string::npos) {
            matches.push_back(static_cast<int>(i));
        }
    }

    return matches;
}

int find_match_position(const std::vector<int> &matches, int visual_line, bool forward) {
    if (matches.empty()) {
        return -1;
    }

    if (forward) {
        for (std::size_t i = 0; i < matches.size(); ++i) {
            if (matches[i] > visual_line) {
                return static_cast<int>(i);
            }
        }
        return 0;
    }

    for (int i = static_cast<int>(matches.size()) - 1; i >= 0; --i) {
        if (matches[static_cast<std::size_t>(i)] < visual_line) {
            return i;
        }
    }
    return static_cast<int>(matches.size()) - 1;
}

void fill_line_with_pair(int y, int cols, int pair_id, int extra_attr) {
    attr_t attrs = COLOR_PAIR(pair_id) | extra_attr;
    mvchgat(y, 0, -1, attrs, 0, nullptr);
    if (cols > 0) {
        move(y, 0);
        attron(attrs);
        for (int x = 0; x < cols; ++x) {
            addch(' ');
        }
        attroff(attrs);
    }
}

void draw_markdown_line(int y,
                        int cols,
                        const visual_line &line,
                        const std::string &search_query,
                        const theme_definition &theme,
                        bool colors_enabled) {
    std::string visible = truncate_to_width_utf8(line.text, cols);
    int pair_id = colors_enabled ? pair_for_line_kind(line.kind) : 0;
    int extra_attr = attr_for_line_kind(line.kind, theme);
    bool style_inline = supports_inline_markdown_styles(line);
    std::vector<styled_segment> segments =
        style_inline ? parse_inline_markdown_styles(visible, extra_attr)
                     : std::vector<styled_segment>{{visible, extra_attr}};

    std::vector<std::pair<std::size_t, std::size_t>> match_ranges;
    if (!search_query.empty()) {
        std::string plain =
            to_lower_ascii(style_inline ? plain_text_from_inline_markdown(visible) : visible);
        std::string query_lower = to_lower_ascii(search_query);
        std::size_t pos = 0;
        while (!query_lower.empty()) {
            pos = plain.find(query_lower, pos);
            if (pos == std::string::npos) {
                break;
            }
            match_ranges.push_back({pos, pos + query_lower.size()});
            pos += query_lower.size();
        }
    }

    move(y, 0);
    std::size_t global_plain_pos = 0;
    std::size_t match_index = 0;
    for (const auto &segment : segments) {
        std::size_t cursor = 0;
        while (cursor < segment.text.size()) {
            std::size_t gpos = global_plain_pos + cursor;

            while (match_index < match_ranges.size() && match_ranges[match_index].second <= gpos) {
                ++match_index;
            }

            bool in_match = false;
            std::size_t run_len = segment.text.size() - cursor;
            if (match_index < match_ranges.size()) {
                std::size_t start = match_ranges[match_index].first;
                std::size_t end = match_ranges[match_index].second;
                if (gpos < start) {
                    run_len = std::min(run_len, start - gpos);
                } else if (gpos < end) {
                    in_match = true;
                    run_len = std::min(run_len, end - gpos);
                }
            }

            std::string chunk = segment.text.substr(cursor, run_len);
            int chunk_attr = segment.attr;
            if (in_match) {
                chunk_attr |= A_REVERSE | A_BOLD;
            }

            if (colors_enabled) {
                attron(COLOR_PAIR(pair_id) | chunk_attr);
                addnstr(chunk.c_str(), static_cast<int>(chunk.size()));
                attroff(COLOR_PAIR(pair_id) | chunk_attr);
            } else {
                attron(chunk_attr);
                addnstr(chunk.c_str(), static_cast<int>(chunk.size()));
                attroff(chunk_attr);
            }

            cursor += run_len;
        }

        global_plain_pos += segment.text.size();
    }
}

void draw_status_bar(int rows,
                     int cols,
                     int scroll_offset,
                     int max_scroll,
                     const std::string &search_query,
                     int current_match_index,
                     int total_matches,
                     bool colors_enabled,
                     const theme_definition &theme) {
    if (rows <= 0) {
        return;
    }

    int y = rows - 1;
    if (colors_enabled) {
        fill_line_with_pair(y, cols, pair_status, theme.status.attr);
    } else {
        move(y, 0);
        clrtoeol();
    }

    std::ostringstream status;
    status << "q:quit  g:toc  t:theme  /:search  n/N:next/prev  "
           << "line:" << (scroll_offset + 1) << "/" << (max_scroll + 1);
    if (!search_query.empty()) {
        status << "  /" << search_query;
        if (total_matches > 0 && current_match_index >= 0) {
            status << " " << (current_match_index + 1) << "/" << total_matches;
        } else {
            status << " 0/0";
        }
    }

    std::string visible = truncate_to_width_utf8(status.str(), cols);
    if (colors_enabled) {
        attron(COLOR_PAIR(pair_status) | theme.status.attr);
        mvaddnstr(y, 0, visible.c_str(), cols);
        attroff(COLOR_PAIR(pair_status) | theme.status.attr);
    } else {
        mvaddnstr(y, 0, visible.c_str(), cols);
    }
}

void draw_screen(const std::string &title,
                 const std::vector<visual_line> &wrapped_lines,
                 int scroll_offset,
                 int rows,
                 int cols,
                 const std::string &search_query,
                 int current_match_index,
                 int total_matches,
                 const theme_definition &theme,
                 bool colors_enabled) {
    erase();

    std::string header = truncate_to_width_utf8(title, cols);
    if (colors_enabled) {
        fill_line_with_pair(0, cols, pair_header, theme.header.attr);
        attron(COLOR_PAIR(pair_header) | theme.header.attr);
        mvaddnstr(0, 0, header.c_str(), cols);
        attroff(COLOR_PAIR(pair_header) | theme.header.attr);

        fill_line_with_pair(1, cols, pair_rule, theme.rule.attr);
        attron(COLOR_PAIR(pair_rule) | theme.rule.attr);
        for (int x = 0; x < cols; ++x) {
            mvaddch(1, x, ACS_HLINE);
        }
        attroff(COLOR_PAIR(pair_rule) | theme.rule.attr);
    } else {
        mvaddnstr(0, 0, header.c_str(), cols);
        for (int x = 0; x < cols; ++x) {
            mvaddch(1, x, ACS_HLINE);
        }
    }

    const int content_top = 2;
    const int content_rows = std::max(0, rows - 3);

    for (int i = 0; i < content_rows; ++i) {
        int y = content_top + i;
        if (colors_enabled) {
            fill_line_with_pair(y, cols, pair_base, theme.base.attr);
        } else {
            move(y, 0);
            clrtoeol();
        }

        int line_index = scroll_offset + i;
        if (line_index < 0 || line_index >= static_cast<int>(wrapped_lines.size())) {
            continue;
        }
        draw_markdown_line(y, cols, wrapped_lines[line_index], search_query, theme, colors_enabled);
    }

    int max_scroll = std::max(0, static_cast<int>(wrapped_lines.size()) - std::max(0, rows - 3));
    draw_status_bar(rows, cols, scroll_offset, max_scroll, search_query, current_match_index, total_matches,
                    colors_enabled, theme);

    refresh();
}

int show_theme_popup(const std::vector<theme_definition> &themes,
                     int current_index,
                     int rows,
                     int cols,
                     bool colors_enabled,
                     const theme_definition &theme) {
    int popup_width = std::max(42, cols / 2);
    popup_width = std::min(popup_width, std::max(20, cols - 4));
    int popup_height = static_cast<int>(themes.size()) + 6;
    popup_height = std::min(popup_height, std::max(8, rows - 2));

    int start_y = std::max(0, (rows - popup_height) / 2);
    int start_x = std::max(0, (cols - popup_width) / 2);

    WINDOW *popup = newwin(popup_height, popup_width, start_y, start_x);
    keypad(popup, TRUE);

    int selected = std::max(0, std::min(current_index, static_cast<int>(themes.size()) - 1));
    int top_index = 0;

    while (true) {
        werase(popup);
        if (colors_enabled) {
            wbkgd(popup, COLOR_PAIR(pair_popup) | theme.popup.attr);
        }
        box(popup, 0, 0);

        std::string title = " Select Theme ";
        mvwaddnstr(popup, 0, std::max(2, (popup_width - static_cast<int>(title.size())) / 2),
                   title.c_str(), popup_width - 4);

        int visible_rows = popup_height - 4;
        if (selected < top_index) {
            top_index = selected;
        }
        if (selected >= top_index + visible_rows) {
            top_index = selected - visible_rows + 1;
        }

        for (int row = 0; row < visible_rows; ++row) {
            int idx = top_index + row;
            if (idx >= static_cast<int>(themes.size())) {
                break;
            }

            bool is_selected = idx == selected;
            std::string option = themes[static_cast<std::size_t>(idx)].display_name;
            option = truncate_to_width_utf8(option, popup_width - 4);
            int y = 2 + row;

            if (colors_enabled && is_selected) {
                wattron(popup, COLOR_PAIR(pair_popup_selected) | theme.popup_selected.attr);
                mvwaddnstr(popup, y, 2, option.c_str(), popup_width - 4);
                wattroff(popup, COLOR_PAIR(pair_popup_selected) | theme.popup_selected.attr);
            } else if (colors_enabled) {
                wattron(popup, COLOR_PAIR(pair_popup) | theme.popup.attr);
                mvwaddnstr(popup, y, 2, option.c_str(), popup_width - 4);
                wattroff(popup, COLOR_PAIR(pair_popup) | theme.popup.attr);
            } else {
                if (is_selected) {
                    wattron(popup, A_REVERSE);
                }
                mvwaddnstr(popup, y, 2, option.c_str(), popup_width - 4);
                if (is_selected) {
                    wattroff(popup, A_REVERSE);
                }
            }
        }

        std::string help = "Enter:apply  Esc:cancel";
        help = truncate_to_width_utf8(help, popup_width - 4);
        mvwaddnstr(popup, popup_height - 2, 2, help.c_str(), popup_width - 4);

        wrefresh(popup);

        int ch = wgetch(popup);
        if (ch == KEY_UP || ch == 'k') {
            selected = std::max(0, selected - 1);
            continue;
        }
        if (ch == KEY_DOWN || ch == 'j') {
            selected = std::min(static_cast<int>(themes.size()) - 1, selected + 1);
            continue;
        }
        if (ch == KEY_PPAGE) {
            selected = std::max(0, selected - std::max(1, visible_rows));
            continue;
        }
        if (ch == KEY_NPAGE) {
            selected = std::min(static_cast<int>(themes.size()) - 1, selected + std::max(1, visible_rows));
            continue;
        }
        if (ch == '\n' || ch == KEY_ENTER || ch == '\r') {
            delwin(popup);
            return selected;
        }
        if (ch == 27 || ch == 'q' || ch == 'Q') {
            delwin(popup);
            return current_index;
        }
        if (ch == KEY_RESIZE) {
            delwin(popup);
            return -2;
        }
    }
}

int show_navigation_popup(const std::vector<heading_nav_entry> &entries,
                          int current_index,
                          int rows,
                          int cols,
                          bool colors_enabled,
                          const theme_definition &theme) {
    if (entries.empty()) {
        return -1;
    }

    int popup_width = std::max(60, (cols * 3) / 4);
    popup_width = std::min(popup_width, std::max(30, cols - 4));
    int popup_height = std::max(12, (rows * 3) / 4);
    popup_height = std::min(popup_height, std::max(10, rows - 2));

    int start_y = std::max(0, (rows - popup_height) / 2);
    int start_x = std::max(0, (cols - popup_width) / 2);

    WINDOW *popup = newwin(popup_height, popup_width, start_y, start_x);
    keypad(popup, TRUE);

    int selected = std::max(0, std::min(current_index, static_cast<int>(entries.size()) - 1));
    int top_index = 0;

    while (true) {
        werase(popup);
        if (colors_enabled) {
            wbkgd(popup, COLOR_PAIR(pair_popup) | theme.popup.attr);
        }
        box(popup, 0, 0);

        std::string title = " Navigation ";
        mvwaddnstr(popup, 0, std::max(2, (popup_width - static_cast<int>(title.size())) / 2),
                   title.c_str(), popup_width - 4);

        int visible_rows = popup_height - 4;
        if (selected < top_index) {
            top_index = selected;
        }
        if (selected >= top_index + visible_rows) {
            top_index = selected - visible_rows + 1;
        }

        for (int row = 0; row < visible_rows; ++row) {
            int idx = top_index + row;
            if (idx >= static_cast<int>(entries.size())) {
                break;
            }

            const heading_nav_entry &entry = entries[static_cast<std::size_t>(idx)];
            std::string indent(std::max(0, entry.level - 1) * 2, ' ');
            std::ostringstream line_stream;
            line_stream << indent << entry.title << "  [" << entry.line << "]";
            std::string option = truncate_to_width_utf8(line_stream.str(), popup_width - 4);

            bool is_selected = idx == selected;
            int y = 2 + row;
            bool is_h1 = entry.level == 1;
            int heading_attr = is_h1 ? A_BOLD : 0;

            if (colors_enabled && is_selected) {
                wattron(popup, COLOR_PAIR(pair_popup_selected) | theme.popup_selected.attr | heading_attr);
                mvwaddnstr(popup, y, 2, option.c_str(), popup_width - 4);
                wattroff(popup, COLOR_PAIR(pair_popup_selected) | theme.popup_selected.attr | heading_attr);
            } else if (colors_enabled) {
                wattron(popup, COLOR_PAIR(pair_popup) | theme.popup.attr | heading_attr);
                mvwaddnstr(popup, y, 2, option.c_str(), popup_width - 4);
                wattroff(popup, COLOR_PAIR(pair_popup) | theme.popup.attr | heading_attr);
            } else {
                if (is_selected) {
                    wattron(popup, A_REVERSE);
                }
                if (is_h1) {
                    wattron(popup, A_BOLD);
                }
                mvwaddnstr(popup, y, 2, option.c_str(), popup_width - 4);
                if (is_h1) {
                    wattroff(popup, A_BOLD);
                }
                if (is_selected) {
                    wattroff(popup, A_REVERSE);
                }
            }
        }

        std::string help = "Enter:jump  Esc:close";
        help = truncate_to_width_utf8(help, popup_width - 4);
        mvwaddnstr(popup, popup_height - 2, 2, help.c_str(), popup_width - 4);

        wrefresh(popup);

        int ch = wgetch(popup);
        if (ch == KEY_UP || ch == 'k') {
            selected = std::max(0, selected - 1);
            continue;
        }
        if (ch == KEY_DOWN || ch == 'j') {
            selected = std::min(static_cast<int>(entries.size()) - 1, selected + 1);
            continue;
        }
        if (ch == KEY_PPAGE) {
            selected = std::max(0, selected - std::max(1, visible_rows));
            continue;
        }
        if (ch == KEY_NPAGE) {
            selected = std::min(static_cast<int>(entries.size()) - 1, selected + std::max(1, visible_rows));
            continue;
        }
        if (ch == '\n' || ch == KEY_ENTER || ch == '\r') {
            delwin(popup);
            return selected;
        }
        if (ch == 27 || ch == 'q' || ch == 'Q') {
            delwin(popup);
            return current_index;
        }
        if (ch == KEY_RESIZE) {
            delwin(popup);
            return -2;
        }
    }
}

std::string prompt_search_query(int rows,
                                int cols,
                                bool colors_enabled,
                                const theme_definition &theme,
                                const std::string &initial_value) {
    std::string query = initial_value;
    int y = rows - 1;

    curs_set(1);
    while (true) {
        if (colors_enabled) {
            fill_line_with_pair(y, cols, pair_status, theme.status.attr);
            attron(COLOR_PAIR(pair_status) | theme.status.attr);
        } else {
            move(y, 0);
            clrtoeol();
        }

        std::string line = "/" + query;
        line = truncate_to_width_utf8(line, cols);
        mvaddnstr(y, 0, line.c_str(), cols);
        move(y, std::min(cols - 1, static_cast<int>(line.size())));
        refresh();

        int ch = getch();
        if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            break;
        }
        if (ch == 27) {
            query.clear();
            break;
        }
        if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (!query.empty()) {
                query.pop_back();
            }
            continue;
        }
        if (ch == KEY_RESIZE) {
            query.clear();
            break;
        }
        if (ch >= 32 && ch <= 126) {
            query.push_back(static_cast<char>(ch));
        }
    }
    curs_set(0);
    return query;
}

int current_toc_index_for_scroll(const std::vector<heading_nav_entry> &entries,
                                 const std::vector<int> &raw_to_visual,
                                 int scroll_offset) {
    if (entries.empty()) {
        return -1;
    }

    int best_index = 0;
    int best_visual_line = -1;

    for (std::size_t i = 0; i < entries.size(); ++i) {
        int raw_line = entries[i].line - 1;
        if (raw_line < 0 || raw_line >= static_cast<int>(raw_to_visual.size())) {
            continue;
        }
        int visual_line = raw_to_visual[static_cast<std::size_t>(raw_line)];
        if (visual_line <= scroll_offset && visual_line >= best_visual_line) {
            best_visual_line = visual_line;
            best_index = static_cast<int>(i);
        }
    }

    return best_index;
}

void run_viewer(const std::string &title,
                const std::vector<source_line> &source_lines,
                const std::vector<heading_nav_entry> &nav_entries) {
    if (setlocale(LC_ALL, "") == nullptr) {
        throw std::runtime_error("Unable to enable UTF-8 locale");
    }

    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(0);

    bool colors_enabled = has_colors();
    if (colors_enabled) {
        start_color();
        use_default_colors();
    }

    std::vector<theme_definition> themes = build_themes();
    std::string saved_key = load_theme_key_from_config();
    int theme_index = find_theme_index(themes, saved_key);
    if (theme_index < 0 || theme_index >= static_cast<int>(themes.size())) {
        theme_index = find_theme_index(themes, default_theme_key);
    }
    if (theme_index < 0) {
        theme_index = 0;
    }

    if (colors_enabled) {
        apply_theme_colors(themes[theme_index]);
    }

    int rows = 0;
    int cols = 0;
    getmaxyx(stdscr, rows, cols);

    int content_width = std::max(1, cols);
    std::vector<int> raw_to_visual;
    std::vector<visual_line> wrapped_lines = build_wrapped_content(source_lines, content_width, &raw_to_visual);
    int scroll_offset = 0;
    std::string search_query;
    std::vector<int> search_matches;
    int current_match_index = -1;

    bool running = true;
    while (running) {
        getmaxyx(stdscr, rows, cols);

        int new_content_width = std::max(1, cols);
        if (new_content_width != content_width) {
            content_width = new_content_width;
            wrapped_lines = build_wrapped_content(source_lines, content_width, &raw_to_visual);
            scroll_offset = 0;
            if (!search_query.empty()) {
                search_matches = build_search_matches(wrapped_lines, search_query);
                if (search_matches.empty()) {
                    current_match_index = -1;
                } else {
                    current_match_index = find_match_position(search_matches, scroll_offset - 1, true);
                }
            }
        }

        int visible_rows = std::max(0, rows - 3);
        int max_scroll = std::max(0, static_cast<int>(wrapped_lines.size()) - visible_rows);
        if (scroll_offset > max_scroll) {
            scroll_offset = max_scroll;
        }

        draw_screen(title, wrapped_lines, scroll_offset, rows, cols, search_query, current_match_index,
                    static_cast<int>(search_matches.size()), themes[theme_index], colors_enabled);

        int ch = getch();
        switch (ch) {
        case 'q':
        case 'Q':
            running = false;
            break;
        case 't':
        case 'T': {
            int selected = show_theme_popup(themes, theme_index, rows, cols, colors_enabled, themes[theme_index]);
            if (selected == -2) {
                break;
            }
            if (selected >= 0 && selected < static_cast<int>(themes.size()) && selected != theme_index) {
                theme_index = selected;
                if (colors_enabled) {
                    apply_theme_colors(themes[theme_index]);
                }
                try {
                    save_theme_key_to_config(themes[theme_index].key);
                } catch (...) {
                }
            }
            break;
        }
        case 'g':
        case 'G': {
            int toc_index = current_toc_index_for_scroll(nav_entries, raw_to_visual, scroll_offset);
            int selected =
                show_navigation_popup(nav_entries, toc_index, rows, cols, colors_enabled, themes[theme_index]);
            if (selected == -2 || selected < 0 || selected >= static_cast<int>(nav_entries.size())) {
                break;
            }
            int raw_line = nav_entries[static_cast<std::size_t>(selected)].line - 1;
            if (raw_line >= 0 && raw_line < static_cast<int>(raw_to_visual.size())) {
                scroll_offset = raw_to_visual[static_cast<std::size_t>(raw_line)];
            }
            break;
        }
        case '/': {
            std::string entered = prompt_search_query(rows, cols, colors_enabled, themes[theme_index], search_query);
            if (entered.empty()) {
                search_query.clear();
                search_matches.clear();
                current_match_index = -1;
                break;
            }
            search_query = entered;
            search_matches = build_search_matches(wrapped_lines, search_query);
            if (search_matches.empty()) {
                current_match_index = -1;
                break;
            }
            current_match_index = find_match_position(search_matches, scroll_offset - 1, true);
            if (current_match_index < 0) {
                current_match_index = 0;
            }
            scroll_offset = search_matches[static_cast<std::size_t>(current_match_index)];
            break;
        }
        case 'n':
            if (!search_matches.empty()) {
                if (current_match_index < 0) {
                    current_match_index = find_match_position(search_matches, scroll_offset - 1, true);
                    if (current_match_index < 0) {
                        current_match_index = 0;
                    }
                } else {
                    current_match_index = (current_match_index + 1) % static_cast<int>(search_matches.size());
                }
                scroll_offset = search_matches[static_cast<std::size_t>(current_match_index)];
            }
            break;
        case 'N':
            if (!search_matches.empty()) {
                if (current_match_index < 0) {
                    current_match_index = find_match_position(search_matches, scroll_offset + 1, false);
                    if (current_match_index < 0) {
                        current_match_index = static_cast<int>(search_matches.size()) - 1;
                    }
                } else {
                    current_match_index =
                        (current_match_index - 1 + static_cast<int>(search_matches.size())) %
                        static_cast<int>(search_matches.size());
                }
                scroll_offset = search_matches[static_cast<std::size_t>(current_match_index)];
            }
            break;
        case KEY_UP:
        case 'k':
            if (scroll_offset > 0) {
                --scroll_offset;
            }
            break;
        case KEY_DOWN:
        case 'j':
            if (scroll_offset < max_scroll) {
                ++scroll_offset;
            }
            break;
        case KEY_PPAGE:
            scroll_offset = std::max(0, scroll_offset - std::max(1, visible_rows));
            break;
        case KEY_NPAGE:
        case ' ':
            scroll_offset = std::min(max_scroll, scroll_offset + std::max(1, visible_rows));
            break;
        case KEY_HOME:
            scroll_offset = 0;
            break;
        case KEY_END:
            scroll_offset = max_scroll;
            break;
        case KEY_RESIZE:
            break;
        default:
            break;
        }
    }

    endwin();
}

void print_usage(const char *program_name) {
    std::cerr << "Usage: " << program_name << " <book.md>\n";
    std::cerr << "Arguments:\n";
    std::cerr << "  <book.md>  Input Markdown file path (optional YAML front matter supported)\n";
}

} // namespace

int main(int argc, char *argv[]) {
    if (argc != 2) {
        print_usage(argv[0]);
        return 1;
    }

    const std::string markdown_path = argv[1];

    try {
        const std::string markdown = read_file_to_string(markdown_path);
        markdown_document doc = parse_markdown_document(markdown);
        if (doc.body_lines.empty()) {
            throw std::runtime_error("Markdown file is empty");
        }

        std::string title = infer_title(doc.body_lines, markdown_path);
        std::vector<source_line> source_lines = build_source_lines(doc.body_lines);
        run_viewer(title, source_lines, doc.nav_entries);
    } catch (const std::exception &ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 2;
    }

    return 0;
}
