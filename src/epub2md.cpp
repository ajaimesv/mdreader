#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "pugixml.hpp"
#include "fkYAML/node.hpp"

namespace {

struct markdown_document {
    std::string title;
    std::vector<std::string> source_lines;
    std::vector<bool> wrap_flags;
};

struct heading_entry {
    int level;
    std::string title;
    int line;
};

std::string shell_escape_single_quoted(const std::string &input) {
    std::string out;
    out.reserve(input.size() + 8);
    out.push_back('\'');
    for (char c : input) {
        if (c == '\'') {
            out += "'\\''";
        } else {
            out.push_back(c);
        }
    }
    out.push_back('\'');
    return out;
}

std::string run_command_and_capture(const std::string &cmd) {
    FILE *pipe = popen(cmd.c_str(), "r");
    if (!pipe) {
        throw std::runtime_error("Failed to run command: " + cmd);
    }

    std::string output;
    char buffer[4096];
    while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr) {
        output += buffer;
    }

    int status = pclose(pipe);
    if (status != 0) {
        throw std::runtime_error("Command failed: " + cmd);
    }

    return output;
}

std::string unzip_read_file(const std::string &epub_path, const std::string &inner_path) {
    const std::string cmd = "unzip -p " + shell_escape_single_quoted(epub_path) + " " +
                            shell_escape_single_quoted(inner_path) + " 2>/dev/null";
    return run_command_and_capture(cmd);
}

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

std::string directory_name(const std::string &path) {
    const std::size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) {
        return "";
    }
    return path.substr(0, slash);
}

std::string join_epub_path(const std::string &base_dir, const std::string &relative_path) {
    if (relative_path.empty()) {
        return base_dir;
    }
    if (base_dir.empty()) {
        return relative_path;
    }
    return base_dir + "/" + relative_path;
}

std::string xml_local_name(const std::string &qualified_name) {
    const std::size_t sep = qualified_name.find(':');
    if (sep == std::string::npos) {
        return to_lower_ascii(qualified_name);
    }
    return to_lower_ascii(qualified_name.substr(sep + 1));
}

bool is_element_named(const pugi::xml_node &node, const std::string &local_name) {
    if (node.type() != pugi::node_element) {
        return false;
    }
    return xml_local_name(node.name()) == local_name;
}

pugi::xml_node find_first_by_local_name(const pugi::xml_node &node, const std::string &local_name) {
    for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
        if (is_element_named(child, local_name)) {
            return child;
        }
        pugi::xml_node recursive = find_first_by_local_name(child, local_name);
        if (recursive) {
            return recursive;
        }
    }
    return pugi::xml_node();
}

std::string extract_container_rootfile(const std::string &container_xml) {
    pugi::xml_document doc;
    pugi::xml_parse_result result = doc.load_string(container_xml.c_str(), pugi::parse_default);
    if (!result) {
        return "";
    }

    pugi::xml_node rootfile = find_first_by_local_name(doc, "rootfile");
    if (!rootfile) {
        return "";
    }
    return rootfile.attribute("full-path").as_string();
}

std::string extract_title_from_opf(const pugi::xml_document &opf_doc) {
    pugi::xml_node title_node = find_first_by_local_name(opf_doc, "title");
    if (!title_node) {
        return "Untitled";
    }
    return trim(title_node.text().as_string());
}

std::unordered_map<std::string, std::string> extract_manifest(const pugi::xml_document &opf_doc) {
    std::unordered_map<std::string, std::string> manifest;
    pugi::xml_node manifest_node = find_first_by_local_name(opf_doc, "manifest");
    if (!manifest_node) {
        return manifest;
    }

    for (pugi::xml_node item = manifest_node.first_child(); item; item = item.next_sibling()) {
        if (!is_element_named(item, "item")) {
            continue;
        }
        std::string id = item.attribute("id").as_string();
        std::string href = item.attribute("href").as_string();
        if (!id.empty() && !href.empty()) {
            manifest[id] = href;
        }
    }

    return manifest;
}

std::vector<std::string> extract_spine_ids(const pugi::xml_document &opf_doc) {
    std::vector<std::string> spine_ids;
    pugi::xml_node spine_node = find_first_by_local_name(opf_doc, "spine");
    if (!spine_node) {
        return spine_ids;
    }

    for (pugi::xml_node itemref = spine_node.first_child(); itemref; itemref = itemref.next_sibling()) {
        if (!is_element_named(itemref, "itemref")) {
            continue;
        }
        std::string idref = itemref.attribute("idref").as_string();
        if (!idref.empty()) {
            spine_ids.push_back(idref);
        }
    }

    return spine_ids;
}

bool is_block_tag(const std::string &name) {
    return name == "p" || name == "div" || name == "section" || name == "article" ||
           name == "blockquote" || name == "tr";
}

void append_line(std::vector<std::string> &lines, std::vector<bool> &wrap_flags, const std::string &line, bool wrap) {
    if (!wrap || !trim(line).empty()) {
        lines.push_back(line);
        wrap_flags.push_back(wrap);
    }
}

void flush_text_line(std::vector<std::string> &lines,
                     std::vector<bool> &wrap_flags,
                     std::string &current_line,
                     bool wrap,
                     bool trim_line) {
    if (current_line.empty()) {
        return;
    }
    std::string final_line = trim_line ? trim(current_line) : current_line;
    append_line(lines, wrap_flags, final_line, wrap);
    current_line.clear();
}

void append_normal_text(std::string &current_line, const std::string &text, bool &pending_space) {
    for (char ch : text) {
        if (std::isspace(static_cast<unsigned char>(ch)) != 0) {
            pending_space = true;
            continue;
        }
        if (pending_space && !current_line.empty()) {
            current_line.push_back(' ');
        }
        current_line.push_back(ch);
        pending_space = false;
    }
}

void materialize_pending_space(std::string &current_line, bool &pending_space) {
    if (pending_space && !current_line.empty()) {
        current_line.push_back(' ');
    }
    pending_space = false;
}

void append_code_text(std::vector<std::string> &lines,
                      std::vector<bool> &wrap_flags,
                      std::string &current_line,
                      const std::string &text) {
    for (char ch : text) {
        if (ch == '\r') {
            continue;
        }
        if (ch == '\n') {
            append_line(lines, wrap_flags, current_line, false);
            current_line.clear();
            continue;
        }
        current_line.push_back(ch);
    }
}

struct render_state {
    bool in_pre = false;
    bool in_code_like = false;
    bool suppress_styles = false;
    bool pending_space = false;
};

bool is_heading_tag(const std::string &name) {
    return name.size() == 2 && name[0] == 'h' && std::isdigit(static_cast<unsigned char>(name[1])) != 0;
}

bool is_inline_code_tag(const std::string &name) {
    return name == "code" || name == "tt" || name == "kbd" || name == "samp";
}

bool class_has_token(const std::string &class_attr, const std::string &token) {
    if (class_attr.empty() || token.empty()) {
        return false;
    }

    std::size_t pos = 0;
    while (pos < class_attr.size()) {
        while (pos < class_attr.size() && std::isspace(static_cast<unsigned char>(class_attr[pos])) != 0) {
            ++pos;
        }
        std::size_t start = pos;
        while (pos < class_attr.size() && std::isspace(static_cast<unsigned char>(class_attr[pos])) == 0) {
            ++pos;
        }
        if (start < pos && class_attr.substr(start, pos - start) == token) {
            return true;
        }
    }
    return false;
}

bool node_has_style_class(const pugi::xml_node &node, const std::string &token) {
    return class_has_token(node.attribute("class").as_string(), token);
}

int docbook_section_heading_level(const pugi::xml_node &heading_node, int fallback_level) {
    const std::string heading_class = heading_node.attribute("class").as_string();
    if (!class_has_token(heading_class, "title")) {
        return fallback_level;
    }

    pugi::xml_node anchor = heading_node.first_child();
    while (anchor && anchor.type() != pugi::node_element) {
        anchor = anchor.next_sibling();
    }
    if (anchor && xml_local_name(anchor.name()) == "a") {
        std::string id = anchor.attribute("id").as_string();
        std::size_t sect_pos = id.find("-sect-");
        if (sect_pos != std::string::npos) {
            std::string sect_suffix = id.substr(sect_pos + 6);
            if (!sect_suffix.empty()) {
                int depth = 1;
                for (char ch : sect_suffix) {
                    if (ch == '.') {
                        ++depth;
                    }
                }
                return std::min(6, depth + 1);
            }
        }
    }

    for (pugi::xml_node parent = heading_node.parent(); parent; parent = parent.parent()) {
        if (parent.type() != pugi::node_element) {
            continue;
        }

        const std::string class_attr = parent.attribute("class").as_string();
        if (class_attr.empty()) {
            continue;
        }

        for (int section = 1; section <= 6; ++section) {
            const std::string token = "sect" + std::to_string(section);
            if (class_has_token(class_attr, token)) {
                return std::min(6, section + 1);
            }
        }

        if (class_has_token(class_attr, "chapter") ||
            class_has_token(class_attr, "appendix") ||
            class_has_token(class_attr, "preface")) {
            return 1;
        }
    }

    return fallback_level;
}

void render_xhtml_node(const pugi::xml_node &node,
                       std::vector<std::string> &lines,
                       std::vector<bool> &wrap_flags,
                       std::string &current_line,
                       render_state &state);

struct table_row_data {
    std::vector<std::string> cells;
    bool has_header_cell = false;
    bool render_as_note = false;
};

std::string escape_markdown_table_cell(std::string text) {
    text = trim(text);
    if (text.empty()) {
        return " ";
    }

    bool has_non_space = false;
    bool punctuation_only = true;
    for (char ch : text) {
        if (std::isspace(static_cast<unsigned char>(ch)) != 0) {
            continue;
        }
        has_non_space = true;
        if (std::isalnum(static_cast<unsigned char>(ch)) != 0) {
            punctuation_only = false;
            break;
        }
    }
    if (has_non_space && punctuation_only && text.find('`') == std::string::npos) {
        return "`" + text + "`";
    }

    std::string escaped;
    escaped.reserve(text.size() + 8);
    for (char ch : text) {
        if (ch == '|') {
            escaped += "\\|";
        } else {
            escaped.push_back(ch);
        }
    }
    return escaped;
}

std::string render_node_as_inline_markdown(const pugi::xml_node &node, bool suppress_styles = false) {
    std::vector<std::string> tmp_lines;
    std::vector<bool> tmp_wrap_flags;
    std::string tmp_current_line;
    render_state tmp_state;
    tmp_state.suppress_styles = suppress_styles;

    for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
        render_xhtml_node(child, tmp_lines, tmp_wrap_flags, tmp_current_line, tmp_state);
    }
    flush_text_line(tmp_lines, tmp_wrap_flags, tmp_current_line, true, true);

    std::string merged;
    for (const std::string &line : tmp_lines) {
        std::string part = trim(line);
        if (part.empty()) {
            continue;
        }
        if (!merged.empty()) {
            merged += " <br> ";
        }
        merged += part;
    }
    return merged;
}

void collect_table_rows(const pugi::xml_node &node, std::vector<table_row_data> &rows) {
    if (!node || node.type() != pugi::node_element) {
        return;
    }

    const std::string tag_name = xml_local_name(node.name());
    if (tag_name == "tr") {
        table_row_data row;
        bool has_spanning_cell = false;
        for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
            if (child.type() != pugi::node_element) {
                continue;
            }
            const std::string cell_tag = xml_local_name(child.name());
            if (cell_tag != "td" && cell_tag != "th") {
                continue;
            }
            row.has_header_cell = row.has_header_cell || (cell_tag == "th");
            if (child.attribute("colspan").as_int() > 1) {
                has_spanning_cell = true;
            }
            row.cells.push_back(escape_markdown_table_cell(render_node_as_inline_markdown(child, true)));
        }
        if (row.cells.size() == 1 && has_spanning_cell) {
            row.render_as_note = true;
        }
        if (!row.cells.empty()) {
            rows.push_back(std::move(row));
        }
        return;
    }

    for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
        collect_table_rows(child, rows);
    }
}

std::string markdown_table_row_line(const table_row_data &row, std::size_t column_count) {
    std::string out = "| ";
    for (std::size_t i = 0; i < column_count; ++i) {
        if (i > 0) {
            out += " | ";
        }
        if (i < row.cells.size()) {
            out += row.cells[i];
        } else {
            out += " ";
        }
    }
    out += " |";
    return out;
}

std::string markdown_table_separator_line(std::size_t column_count) {
    std::string out = "|";
    for (std::size_t i = 0; i < column_count; ++i) {
        out += " --- |";
    }
    return out;
}

std::string replace_all(std::string text, const std::string &from, const std::string &to) {
    if (from.empty()) {
        return text;
    }
    std::size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        pos += to.size();
    }
    return text;
}

std::vector<std::string> split_note_lines(const std::string &note_text) {
    std::string normalized = replace_all(note_text, " <br> ", "\n");
    normalized = replace_all(normalized, "<br>", "\n");
    std::vector<std::string> lines;
    std::istringstream stream(normalized);
    std::string line;
    while (std::getline(stream, line)) {
        std::string cleaned = trim(line);
        if (!cleaned.empty()) {
            lines.push_back(cleaned);
        }
    }
    return lines;
}

bool starts_with_numeric_footnote_marker(const std::string &text) {
    std::string cleaned = trim(text);
    if (cleaned.size() < 3 || cleaned[0] != '[') {
        return false;
    }
    std::size_t i = 1;
    while (i < cleaned.size() && std::isdigit(static_cast<unsigned char>(cleaned[i])) != 0) {
        ++i;
    }
    return i > 1 && i < cleaned.size() && cleaned[i] == ']';
}

void render_xhtml_node(const pugi::xml_node &node,
                       std::vector<std::string> &lines,
                       std::vector<bool> &wrap_flags,
                       std::string &current_line,
                       render_state &state) {
    if (node.type() == pugi::node_pcdata || node.type() == pugi::node_cdata) {
        if (state.in_pre) {
            append_code_text(lines, wrap_flags, current_line, node.value());
        } else {
            append_normal_text(current_line, node.value(), state.pending_space);
        }
        return;
    }

    if (node.type() != pugi::node_element) {
        for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
            render_xhtml_node(child, lines, wrap_flags, current_line, state);
        }
        return;
    }

    const std::string tag_name = xml_local_name(node.name());
    if (tag_name == "head" || tag_name == "title" || tag_name == "script" || tag_name == "style") {
        return;
    }

    if (tag_name == "pre") {
        flush_text_line(lines, wrap_flags, current_line, true, true);
        append_line(lines, wrap_flags, "```", false);
        bool old_pre = state.in_pre;
        bool old_pending = state.pending_space;
        state.in_pre = true;
        state.pending_space = false;
        for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
            render_xhtml_node(child, lines, wrap_flags, current_line, state);
        }
        flush_text_line(lines, wrap_flags, current_line, false, false);
        append_line(lines, wrap_flags, "```", false);
        state.in_pre = old_pre;
        state.pending_space = old_pending;
        return;
    }

    if (state.in_pre) {
        if (tag_name == "br") {
            append_line(lines, wrap_flags, current_line, false);
            current_line.clear();
            return;
        }
        for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
            render_xhtml_node(child, lines, wrap_flags, current_line, state);
        }
        return;
    }

    if (tag_name == "table") {
        flush_text_line(lines, wrap_flags, current_line, true, true);
        std::vector<table_row_data> rows;
        collect_table_rows(node, rows);
        if (!rows.empty()) {
            std::vector<table_row_data> normal_rows;
            std::vector<std::string> note_lines;
            for (const auto &row : rows) {
                bool has_nonempty_tail_cell = false;
                for (std::size_t i = 1; i < row.cells.size(); ++i) {
                    if (!trim(row.cells[i]).empty()) {
                        has_nonempty_tail_cell = true;
                        break;
                    }
                }
                bool looks_like_note = !row.cells.empty() &&
                                       starts_with_numeric_footnote_marker(row.cells[0]) &&
                                       !has_nonempty_tail_cell;
                if ((row.render_as_note || looks_like_note) && !row.cells.empty()) {
                    std::vector<std::string> split = split_note_lines(row.cells[0]);
                    note_lines.insert(note_lines.end(), split.begin(), split.end());
                } else {
                    normal_rows.push_back(row);
                }
            }

            std::size_t column_count = 0;
            for (const auto &row : normal_rows) {
                column_count = std::max(column_count, row.cells.size());
            }
            if (column_count > 0 && !normal_rows.empty()) {
                append_line(lines, wrap_flags, "", false);
                append_line(lines, wrap_flags, markdown_table_row_line(normal_rows[0], column_count), true);
                if (normal_rows.size() > 1) {
                    append_line(lines, wrap_flags, markdown_table_separator_line(column_count), true);
                }
                for (std::size_t i = 1; i < normal_rows.size(); ++i) {
                    append_line(lines, wrap_flags, markdown_table_row_line(normal_rows[i], column_count), true);
                }
                append_line(lines, wrap_flags, "", false);
            }

            if (!note_lines.empty()) {
                for (const auto &note_line : note_lines) {
                    append_line(lines, wrap_flags, note_line, true);
                }
                append_line(lines, wrap_flags, "", false);
            }
        }
        return;
    }

    if (is_inline_code_tag(tag_name)) {
        materialize_pending_space(current_line, state.pending_space);
        bool old_code_like = state.in_code_like;
        state.in_code_like = true;
        if (!state.suppress_styles) {
            current_line.push_back('`');
        }
        for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
            render_xhtml_node(child, lines, wrap_flags, current_line, state);
        }
        state.in_code_like = old_code_like;
        if (!state.suppress_styles) {
            current_line.push_back('`');
        }
        return;
    }

    if (!state.in_code_like && !state.suppress_styles && (tag_name == "strong" || tag_name == "b")) {
        materialize_pending_space(current_line, state.pending_space);
        current_line += "**";
        for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
            render_xhtml_node(child, lines, wrap_flags, current_line, state);
        }
        current_line += "**";
        return;
    }

    if (!state.in_code_like && !state.suppress_styles && (tag_name == "em" || tag_name == "i")) {
        materialize_pending_space(current_line, state.pending_space);
        current_line.push_back('*');
        for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
            render_xhtml_node(child, lines, wrap_flags, current_line, state);
        }
        current_line.push_back('*');
        return;
    }

    if (!state.in_code_like && !state.suppress_styles && tag_name == "span") {
        bool as_bold = node_has_style_class(node, "bold");
        bool as_italic = node_has_style_class(node, "emphasis") || node_has_style_class(node, "italic");
        bool has_element_child = false;
        for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
            if (child.type() == pugi::node_element) {
                has_element_child = true;
                break;
            }
        }
        if (has_element_child) {
            as_bold = false;
            as_italic = false;
        }
        if (as_bold || as_italic) {
            materialize_pending_space(current_line, state.pending_space);
            if (as_bold) {
                current_line += "**";
            }
            if (as_italic) {
                current_line.push_back('*');
            }
            for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
                render_xhtml_node(child, lines, wrap_flags, current_line, state);
            }
            if (as_italic) {
                current_line.push_back('*');
            }
            if (as_bold) {
                current_line += "**";
            }
            return;
        }
    }

    if (is_heading_tag(tag_name)) {
        flush_text_line(lines, wrap_flags, current_line, true, true);
        int fallback_level = std::max(1, tag_name[1] - '0');
        int heading_level = docbook_section_heading_level(node, fallback_level);
        current_line = std::string(std::max(1, heading_level), '#') + " ";
        state.pending_space = false;
        for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
            render_xhtml_node(child, lines, wrap_flags, current_line, state);
        }
        flush_text_line(lines, wrap_flags, current_line, true, true);
        return;
    }

    if (tag_name == "li") {
        flush_text_line(lines, wrap_flags, current_line, true, true);
        current_line = "- ";
        state.pending_space = false;
        for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
            render_xhtml_node(child, lines, wrap_flags, current_line, state);
        }
        flush_text_line(lines, wrap_flags, current_line, true, true);
        return;
    }

    if (tag_name == "br") {
        flush_text_line(lines, wrap_flags, current_line, true, true);
        return;
    }

    for (pugi::xml_node child = node.first_child(); child; child = child.next_sibling()) {
        render_xhtml_node(child, lines, wrap_flags, current_line, state);
    }

    if (is_block_tag(tag_name) || tag_name == "ul" || tag_name == "ol") {
        flush_text_line(lines, wrap_flags, current_line, true, true);
    }
}

bool parse_xhtml_to_markdown_lines(const std::string &xhtml,
                                   std::vector<std::string> &lines,
                                   std::vector<bool> &wrap_flags) {
    pugi::xml_document doc;
    pugi::xml_parse_result result =
        doc.load_string(xhtml.c_str(), pugi::parse_default | pugi::parse_ws_pcdata);
    if (!result) {
        return false;
    }

    std::string current_line;
    render_state state;
    render_xhtml_node(doc, lines, wrap_flags, current_line, state);
    flush_text_line(lines, wrap_flags, current_line, true, true);
    return true;
}

markdown_document load_epub_document(const std::string &epub_path) {
    const std::string container_xml = unzip_read_file(epub_path, "META-INF/container.xml");
    if (container_xml.empty()) {
        throw std::runtime_error("Unable to read META-INF/container.xml from EPUB");
    }

    const std::string opf_path = extract_container_rootfile(container_xml);
    if (opf_path.empty()) {
        throw std::runtime_error("Unable to locate OPF path in container.xml");
    }

    const std::string opf_text = unzip_read_file(epub_path, opf_path);
    if (opf_text.empty()) {
        throw std::runtime_error("Unable to read OPF package file: " + opf_path);
    }

    pugi::xml_document opf_doc;
    pugi::xml_parse_result opf_result = opf_doc.load_string(opf_text.c_str(), pugi::parse_default);
    if (!opf_result) {
        throw std::runtime_error("Unable to parse OPF package file: " + opf_path);
    }

    markdown_document doc;
    doc.title = extract_title_from_opf(opf_doc);

    const auto manifest = extract_manifest(opf_doc);
    const auto spine_ids = extract_spine_ids(opf_doc);
    const std::string opf_dir = directory_name(opf_path);

    if (spine_ids.empty()) {
        throw std::runtime_error("No spine entries found in OPF");
    }

    for (const std::string &idref : spine_ids) {
        auto manifest_it = manifest.find(idref);
        if (manifest_it == manifest.end()) {
            continue;
        }

        const std::string content_path = join_epub_path(opf_dir, manifest_it->second);
        std::string content = unzip_read_file(epub_path, content_path);
        if (content.empty()) {
            continue;
        }

        if (!parse_xhtml_to_markdown_lines(content, doc.source_lines, doc.wrap_flags)) {
            std::string plain_fallback = trim(content);
            if (!plain_fallback.empty()) {
                append_line(doc.source_lines, doc.wrap_flags, plain_fallback, true);
            }
        }
    }

    if (doc.source_lines.empty()) {
        throw std::runtime_error("No readable text content found in EPUB spine");
    }

    return doc;
}

std::vector<std::string> format_markdown_lines(const markdown_document &doc) {
    std::vector<std::string> out;

    if (!trim(doc.title).empty()) {
        out.push_back("# " + trim(doc.title));
        out.push_back("");
    }

    const std::size_t count = std::min(doc.source_lines.size(), doc.wrap_flags.size());
    bool in_code_block = false;

    for (std::size_t i = 0; i < count; ++i) {
        const std::string &line = doc.source_lines[i];
        bool wrap = doc.wrap_flags[i];

        if (!wrap) {
            out.push_back(line);
            if (line == "```") {
                if (in_code_block) {
                    out.push_back("");
                }
                in_code_block = !in_code_block;
            }
            continue;
        }

        if (trim(line).empty()) {
            continue;
        }

        out.push_back(line);
        if (!in_code_block) {
            out.push_back("");
        }
    }

    while (!out.empty() && out.back().empty()) {
        out.pop_back();
    }

    return out;
}

std::vector<heading_entry> extract_headings(const std::vector<std::string> &markdown_lines, int max_depth) {
    std::vector<heading_entry> headings;
    const std::regex heading_regex(R"re(^(#{1,6})\s+(.+?)\s*$)re");
    std::smatch match;
    bool in_code_block = false;

    for (std::size_t i = 0; i < markdown_lines.size(); ++i) {
        const std::string &line = markdown_lines[i];
        if (trim(line) == "```") {
            in_code_block = !in_code_block;
            continue;
        }
        if (in_code_block) {
            continue;
        }
        if (!std::regex_match(line, match, heading_regex)) {
            continue;
        }

        int level = static_cast<int>(match[1].str().size());
        if (level > max_depth) {
            continue;
        }

        std::string title = trim(match[2].str());
        if (title.empty()) {
            continue;
        }

        headings.push_back({level, title, static_cast<int>(i) + 1});
    }

    return headings;
}

std::string build_yaml_front_matter(const std::vector<heading_entry> &headings) {
    fkyaml::node root = fkyaml::node::mapping();
    root["headers"] = fkyaml::node::sequence();

    for (const heading_entry &entry : headings) {
        fkyaml::node item = fkyaml::node::mapping();
        item["level"] = entry.level;
        item["title"] = entry.title;
        item["line"] = entry.line;
        root["headers"].as_seq().push_back(std::move(item));
    }

    std::string yaml = fkyaml::node::serialize(root);
    return "---\n" + yaml + "---\n\n";
}

int parse_depth(const std::string &value) {
    try {
        int depth = std::stoi(value);
        if (depth < 1 || depth > 6) {
            throw std::runtime_error("Depth must be between 1 and 6");
        }
        return depth;
    } catch (const std::invalid_argument &) {
        throw std::runtime_error("Depth must be a number between 1 and 6");
    } catch (const std::out_of_range &) {
        throw std::runtime_error("Depth must be a number between 1 and 6");
    }
}

void print_usage(const char *program_name) {
    std::cerr << "Usage: " << program_name << " [options] <book.epub>\n";
    std::cerr << "Options:\n";
    std::cerr << "  --heading-depth N, -d N  Include headings up to level N (1-6, default: 2)\n";
    std::cerr << "  --no-headings            Do not emit YAML heading front matter\n";
    std::cerr << "Arguments:\n";
    std::cerr << "  <book.epub>              Input EPUB file path\n";
}

} // namespace

int main(int argc, char *argv[]) {
    int depth = 2;
    bool emit_headings = true;
    std::string epub_path;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--heading-depth" || arg == "-d") {
            if (i + 1 >= argc) {
                print_usage(argv[0]);
                return 1;
            }
            depth = parse_depth(argv[++i]);
            continue;
        }
        if (arg == "--no-headings") {
            emit_headings = false;
            continue;
        }
        if (!epub_path.empty()) {
            print_usage(argv[0]);
            return 1;
        }
        epub_path = arg;
    }

    if (epub_path.empty()) {
        print_usage(argv[0]);
        return 1;
    }

    try {
        markdown_document doc = load_epub_document(epub_path);
        std::vector<std::string> markdown_lines = format_markdown_lines(doc);
        if (emit_headings) {
            std::vector<heading_entry> headings = extract_headings(markdown_lines, depth);
            std::cout << build_yaml_front_matter(headings);
        }

        for (const std::string &line : markdown_lines) {
            std::cout << line << "\n";
        }
    } catch (const std::exception &ex) {
        std::cerr << "Error: " << ex.what() << "\n";
        return 2;
    }

    return 0;
}
