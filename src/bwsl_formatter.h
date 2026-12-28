// Whitespace-only formatting for BWSL sources, including standalone modules.
// Keep spelling and comments from the lexer. Formatting requires neither
// module resolution nor a successful compilation of the shader.
#pragma once

#include "phases/lexing/bwsl_lexer.h"
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace BWSL::Formatting {

enum class Layout { Plain, Block, Members, UseList, Initializer, Arguments, Index };
enum class Role { Normal, Comment, LineComment, Prefix, Postfix, Scope, TypeOpen, TypeClose, TernaryColon };

struct Item {
    std::string_view text;
    TokenType type;
    unsigned breaks; // Newlines since the preceding token or comment, capped at two
    Role role = Role::Normal;
    Layout layout = Layout::Plain;
    bool multiline = false;

    bool comment() const { return role == Role::Comment || role == Role::LineComment; }
};

inline bool Scan(const std::string& source, std::vector<Item>& items, std::string& error) {
    if (source.size() >= UINT32_MAX) {
        error = "source is too large for the lexer";
        return false;
    }
    alignas(64) u8 storage[16 * 1024];
    BWSL_Arena arena;
    arena.Initialize(storage, sizeof(storage));
    arena.EnableGrowth(256 * 1024);
    TokenStream stream;
    stream.Init(&arena, source.data(), source.size());
    ArenaArray<Lexer::CommentSpan> comments{};
    Lexer lexer(source, stream);
    lexer.CaptureComments(comments);
    lexer.Tokenize();
    auto fail = [&](u32 offset, const char* message) {
        auto loc = lexer.GetSourceLocation(offset);
        error = std::to_string(loc.line) + ":" + std::to_string(loc.column) + ": " + message;
        return false;
    };
    items.reserve(stream.Count() + comments.count);
    size_t cursor = 0;
    u32 comment = 0;
    for (u32 i = 0; i < stream.Count();) {
        TokenType type = stream.GetType(i);
        u32 begin = stream.GetOffset(i);
        if (type == ERROR_TOKEN) return fail(begin, "invalid token or unterminated string");
        size_t end = size_t(begin) + stream.GetLength(i);
        // The lexer exposes only the contents of strings and decorators.
        if (type == STRING || type == AT) --begin;
        if (type == STRING) ++end;
        Role role = Role::Normal;
        if (comment < comments.count && comments[comment].begin < begin) {
            const auto& span = comments[comment++];
            if (!span.closed) return fail(span.begin, "unterminated block comment");
            begin = span.begin;
            end = span.end;
            type = EOF_TOKEN; // A comment has no syntactic token kind.
            role = source[begin + 1] == '/' ? Role::LineComment : Role::Comment;
            if (role == Role::LineComment && source[end - 1] == '\r') --end;
        } else {
            ++i;
        }
        unsigned breaks = 0;
        for (; cursor < begin; ++cursor) {
            char c = source[cursor];
            if (c == '\n') breaks = std::min(breaks + 1, 2u);
            else if (c != ' ' && c != '\t' && c != '\r')
                return fail(static_cast<u32>(cursor), "unrecognized source text");
        }
        if (type == EOF_TOKEN && role == Role::Normal) break;
        if (begin != cursor || end <= begin || end > source.size())
            return fail(begin, "inconsistent token span");
        items.push_back({std::string_view(source).substr(begin, end - begin), type, breaks, role});
        cursor = end;
    }
    return true;
}

inline bool Opening(TokenType type) {
    return type == LEFT_BRACE || type == LEFT_PAREN || type == LEFT_BRACKET;
}

inline bool Closing(TokenType type) {
    return type == RIGHT_BRACE || type == RIGHT_PAREN || type == RIGHT_BRACKET;
}

inline bool EndsExpression(const Item& item) {
    return item.type == IDENTIFIER || item.type == NUMBER || item.type == STRING ||
           item.type == RIGHT_PAREN || item.type == RIGHT_BRACKET || item.type == TRUE ||
           item.type == FALSE || item.type == SELF || item.type == IT || item.type == NULL_TOKEN ||
           item.type == T || item.type == U || item.type == V || item.role == Role::Postfix;
}

inline bool Control(TokenType type) {
    return type == IF || type == FOR || type == FOREACH || type == WHILE ||
           type == SWITCH || type == UNTIL || type == RETURN || type == CASE;
}

// Classify ambiguous punctuation using the previous and next code tokens.
// Comments remain in the output stream but do not participate in lookahead.
inline bool Classify(std::vector<Item>& items, std::string& error) {
    std::vector<size_t> code;
    for (size_t i = 0; i < items.size(); ++i)
        if (!items[i].comment()) code.push_back(i);
    const Item edge{{}, EOF_TOKEN, 0};
    struct Frame {
        size_t open;
        unsigned questions = 0;
        bool lineBreak = false;
    };
    std::vector<Frame> stack;
    unsigned outerQuestions = 0;
    bool resourceType = false;
    for (size_t k = 0; k < code.size(); ++k) {
        size_t i = code[k];
        Item& x = items[i];
        const Item& prev = k ? items[code[k - 1]] : edge;
        TokenType before = k >= 2 ? items[code[k - 2]].type : EOF_TOKEN;
        TokenType next = k + 1 < code.size() ? items[code[k + 1]].type : EOF_TOKEN;
        TokenType after = k + 2 < code.size() ? items[code[k + 2]].type : EOF_TOKEN;
        if (!stack.empty() && x.breaks) stack.back().lineBreak = true;
        if (Opening(x.type)) {
            if (x.type == LEFT_PAREN) x.layout = Layout::Arguments;
            else if (x.type == LEFT_BRACKET) x.layout = Layout::Index;
            else if (before == USE || prev.type == USE) x.layout = Layout::UseList;
            else if (prev.type == ASSIGN || (!stack.empty() &&
                     items[stack.back().open].layout == Layout::Initializer))
                x.layout = Layout::Initializer;
            else if (prev.type == RESOURCES || prev.type == ATTRIBUTES ||
                     prev.type == INPUTS || prev.type == OUTPUTS || before == ENUM)
                x.layout = Layout::Members;
            else x.layout = Layout::Block;
            stack.push_back({i});
        } else if (Closing(x.type)) {
            TokenType expected = x.type == RIGHT_PAREN ? LEFT_PAREN :
                                 x.type == RIGHT_BRACKET ? LEFT_BRACKET : LEFT_BRACE;
            if (stack.empty() || items[stack.back().open].type != expected) {
                error = "unmatched '" + std::string(x.text) + "'";
                return false;
            }
            size_t open = stack.back().open;
            Item& left = items[open];
            x.layout = left.layout;
            bool block = left.layout == Layout::Block || left.layout == Layout::Members;
            // Keep compact lists together. Only delimiters whose own contents
            // span lines add indentation, even for nested calls like f(g(...)).
            left.multiline = x.multiline = (block && i > open + 1) || stack.back().lineBreak;
            stack.pop_back();
        } else if (x.type == QUESTION || x.type == COLON) {
            unsigned& pending = stack.empty() ? outerQuestions : stack.back().questions;
            if (x.type == QUESTION) ++pending;
            else if (pending) {
                --pending;
                x.role = Role::TernaryColon;
            }
        } else if (x.type == DOUBLE_COLON && next != LEFT_PAREN) {
            x.role = Role::Scope;
        } else if (x.type == LESS && (prev.type == BUFFER || prev.type == CBUFFER)) {
            x.role = Role::TypeOpen;
            resourceType = true;
        } else if (x.type == GREATER && resourceType) {
            x.role = Role::TypeClose;
            resourceType = false;
        } else if (x.type == BITWISE_XOR) {
            // The same spelling covers a type suffix, address-of, dereference
            // and binary XOR. A following minus starts subtraction after p^.
            bool core = prev.type <= VOID || (prev.type >= DOUBLE && prev.type <= DMAT4);
            bool declaration = next == IDENTIFIER &&
                (before == LEFT_PAREN || before == COMMA || before == CONST ||
                 before == SEMICOLON || before == LEFT_BRACE || before == DOUBLE_COLON) &&
                (after == COMMA || after == RIGHT_PAREN || after == ASSIGN || after == SEMICOLON);
            bool rhs = next == IDENTIFIER || next == NUMBER || next == LEFT_PAREN ||
                       next == NOT || next == BITWISE_NOT || next <= VOID;
            if (core || declaration) x.role = Role::Postfix;
            else if (!EndsExpression(prev)) x.role = Role::Prefix;
            else if (!rhs) x.role = Role::Postfix;
        } else if (x.type == INCREMENT || x.type == DECREMENT) {
            x.role = EndsExpression(prev) ? Role::Postfix : Role::Prefix;
        } else if (x.type == NOT || x.type == BITWISE_NOT ||
                   ((x.type == PLUS || x.type == MINUS) && !EndsExpression(prev))) {
            x.role = Role::Prefix;
        }
    }
    if (!stack.empty()) {
        error = "unclosed '" + std::string(items[stack.back().open].text) + "'";
        return false;
    }
    return true;
}

inline bool Space(const Item& a, const Item& b) {
    if (b.type == COMMA || b.type == SEMICOLON || b.type == RIGHT_PAREN ||
        b.type == RIGHT_BRACKET || (b.type == COLON && b.role != Role::TernaryColon))
        return false;
    if (a.comment() || b.comment()) return true;
    if (a.type == LEFT_BRACE && b.type == RIGHT_BRACE) return false;
    if (a.type == LEFT_BRACE || b.type == RIGHT_BRACE)
        return a.layout == Layout::UseList || b.layout == Layout::UseList;
    if (a.type == LEFT_PAREN || a.type == LEFT_BRACKET ||
        a.type == DOT || b.type == DOT || a.role == Role::Scope || b.role == Role::Scope ||
        b.role == Role::TypeOpen || a.role == Role::TypeOpen || b.role == Role::TypeClose ||
        b.role == Role::Postfix) return false;
    if (a.role == Role::Prefix) {
        // Avoid forming a different token in e.g. - -x.
        return (a.type == PLUS && b.text.front() == '+') ||
               (a.type == MINUS && b.text.front() == '-');
    }
    if (a.type == DOT_DOT || a.type == DOT_DOT_EQUAL ||
        b.type == DOT_DOT || b.type == DOT_DOT_EQUAL) return false;
    if (b.type == LEFT_BRACKET) return a.type == STRING || a.type == ASSIGN || a.type == COMMA;
    if (b.type == LEFT_PAREN)
        return Control(a.type) || a.type == DOUBLE_COLON || a.type == COMMA ||
               a.type == COLON || a.type == QUESTION || a.type == ARROW || a.type == IN ||
               (a.type >= PLUS && a.type <= RIGHT_SHIFT_ASSIGN && a.role == Role::Normal);
    return true;
}

inline std::string Render(const std::vector<Item>& items) {
    std::string result;
    std::vector<const Item*> stack;
    const Item edge{{}, EOF_TOKEN, 0};
    unsigned depth = 0;
    for (size_t i = 0; i < items.size(); ++i) {
        const Item& x = items[i];
        const Item& prev = i ? items[i - 1] : edge;
        TokenType next = i + 1 < items.size() ? items[i + 1].type : EOF_TOKEN;
        if (Closing(x.type)) {
            if (stack.back()->multiline) --depth;
            stack.pop_back();
        }
        Layout parent = stack.empty() ? Layout::Plain : stack.back()->layout;
        bool inExpression = parent == Layout::Arguments || parent == Layout::Index;
        bool afterOpen = prev.type == LEFT_BRACE && prev.multiline;
        bool beforeClose = x.type == RIGHT_BRACE && x.multiline;
        bool line = x.breaks != 0;
        bool trailing = x.comment() && !line;
        if (prev.role == Role::LineComment || beforeClose) line = true;
        else if (trailing) line = false;
        else if (afterOpen || (prev.type == SEMICOLON && !inExpression)) line = true;
        else if (prev.type == RIGHT_BRACE && prev.layout != Layout::Initializer)
            line = x.type != ELSE && x.type != UNTIL && x.type != SEMICOLON &&
                   x.type != RIGHT_PAREN && x.type != COMMA && x.type != DOT;
        else if (prev.type == COMMA && parent == Layout::Members) line = true;
        else if (parent == Layout::Members && next == COLON && !x.comment() &&
                 prev.type != RIGHT_PAREN && prev.type != AT && !prev.comment()) line = true;
        else if (x.type == LEFT_BRACE || x.type == SEMICOLON || x.type == COMMA) line = false;
        else if (!inExpression && (x.type == IMPORT || x.type == USING || x.type == PASS ||
                 x.type == CASE || x.type == DEFAULT || x.type == STRUCT || x.type == ENUM ||
                 (prev.type != USE && next == LEFT_BRACE &&
                  (x.type == ATTRIBUTES || x.type == RESOURCES || x.type == OUTPUTS ||
                   x.type == INPUTS || x.type == VARIANTS || x.type == RULES)))) line = true;

        if (i && line) {
            result += '\n';
            if (x.breaks == 2 && !afterOpen && !beforeClose) result += '\n';
            bool continuation = !inExpression && !x.comment() && !prev.comment() &&
                ((prev.type >= PLUS && prev.type <= RIGHT_SHIFT_ASSIGN &&
                  prev.role == Role::Normal) || prev.type == QUESTION ||
                 x.type == DOT || x.type == QUESTION || x.role == Role::TernaryColon);
            result.append(4u * (depth + continuation), ' ');
        } else if (i && Space(prev, x)) {
            result += ' ';
        }
        result.append(x.text);
        if (Opening(x.type)) {
            stack.push_back(&x);
            if (x.multiline) ++depth;
        }
    }
    if (!result.empty()) result += '\n';
    return result;
}

inline bool Format(const std::string& source, std::string& output, std::string& error) {
    std::vector<Item> items;
    if (!Scan(source, items, error) || !Classify(items, error)) return false;
    output = Render(items);

    // Refuse to emit a change if joining punctuation could have changed the
    // lexer's interpretation. Comments and the spelling of literals count.
    std::vector<Item> check;
    if (!Scan(output, check, error)) return false;
    if (items.size() != check.size() ||
        !std::equal(items.begin(), items.end(), check.begin(), [](const Item& a, const Item& b) {
            return a.type == b.type && a.text == b.text;
        })) {
        error = "formatting would change the token stream";
        return false;
    }
    // A bounds decorator on the type's line is a suffix. On a new line
    // it belongs to the next declaration. An opening brace starts a list
    // so the first decorator can always move to its own line.
    for (size_t i = 1; i < items.size(); ++i) {
        if (items[i].text != "@bounds" || bool(items[i].breaks) == bool(check[i].breaks))
            continue;
        TokenType prev = items[i - 1].type;
        if (prev != LEFT_BRACE && prev != SEMICOLON && prev != COMMA && prev != RIGHT_BRACE) {
            error = "formatting would move a bounds annotation";
            return false;
        }
    }
    return true;
}

} // namespace BWSL::Formatting
