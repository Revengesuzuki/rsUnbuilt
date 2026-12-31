// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Revengesuzuki
#include "condition.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <memory>

bool holds(const Need& n, const MacroState& s)
{
    if (n.op == Need::Defined || n.op == Need::Undefined)
        return s.defined == (n.op == Need::Defined);
    if (s.defined && !s.number)
        return false; // unknown, better ask for it
    const Value v = s.defined ? *s.number : 0;
    switch (n.op) {
    case Need::True: return v != 0;
    case Need::False: return v == 0;
    case Need::Eq: return v == n.value;
    case Need::Ne: return v != n.value;
    case Need::Lt: return v < n.value;
    case Need::Le: return v <= n.value;
    case Need::Gt: return v > n.value;
    case Need::Ge: return v >= n.value;
    default: return false;
    }
}

namespace {

struct Node {
    enum Type { Unknown, Number, Name, IsDefined, Not, And, Or, Compare, Arithmetic } type = Unknown;
    Value value = 0;
    std::string text; // the name, or the operator
    std::string whole; // the expression with a space between all parts
    std::unique_ptr<Node> a, b;
};
using Tree = std::unique_ptr<Node>;

Tree make(Node::Type t, Tree a = nullptr, Tree b = nullptr)
{
    auto n = std::make_unique<Node>();
    n->type = t;
    n->a = std::move(a);
    n->b = std::move(b);
    return n;
}

Value compute(const std::string& op, Value a, Value b)
{
    const auto ua = static_cast<unsigned long long>(a), ub = static_cast<unsigned long long>(b);
    if (op == "+") return Value(ua + ub);
    if (op == "-") return Value(ua - ub);
    if (op == "*") return Value(ua * ub);
    if (op == "/") return b > 0 ? a / b : 0;
    if (op == "%") return b > 0 ? a % b : 0;
    if (op == "<<") return b >= 0 && b < 63 ? Value(ua << ub) : 0;
    if (op == ">>") return b >= 0 && b < 63 ? Value(ua >> ub) : 0;
    if (op == "&") return a & b;
    if (op == "|") return a | b;
    return a ^ b;
}

class Parser {
public:
    explicit Parser(const std::string& s)
    {
        for (size_t i = 0; i < s.size();) {
            if (std::isspace(static_cast<unsigned char>(s[i]))) {
                ++i;
            } else if (is_word(s[i])) {
                size_t b = i;
                while (i < s.size() && (is_word(s[i]) || s[i] == '\''))
                    ++i;
                t_.push_back(s.substr(b, i - b));
            } else {
                static const char* const two[] = {"&&", "||", "==", "!=", "<=", ">=", "<<", ">>"};
                size_t n = 1;
                for (const char* p : two)
                    if (s.compare(i, 2, p) == 0)
                        n = 2;
                t_.push_back(s.substr(i, n));
                i += n;
            }
        }
    }

    Tree parse()
    {
        if (t_.size() > most_parts)
            return make(Node::Unknown);
        Tree n = binary(0);
        return p_ == t_.size() ? std::move(n) : make(Node::Unknown);
    }

private:
    static constexpr size_t most_parts = 2000; // the tree is walked by functions that call themselves
    std::vector<std::string> t_;
    size_t p_ = 0;
    int depth_ = 0;

    const std::string& peek() const
    {
        static const std::string end;
        return p_ < t_.size() ? t_[p_] : end;
    }

    static int level(const std::string& op)
    {
        static const std::vector<std::vector<std::string>> levels = {
            {"?"}, {"||"}, {"&&"}, {"|"}, {"^"}, {"&"}, {"==", "!="}, {"<", ">", "<=", ">="}, {"<<", ">>"}, {"+", "-"}, {"*", "/", "%"}};
        for (size_t i = 0; i < levels.size(); ++i)
            if (std::find(levels[i].begin(), levels[i].end(), op) != levels[i].end())
                return int(i);
        return -1;
    }

    Tree with_text(Tree n, size_t from) const
    {
        n->whole.clear();
        for (size_t i = from; i < std::min(p_, t_.size()); ++i)
            n->whole += (i > from ? " " : "") + t_[i];
        return n;
    }

    Tree binary(int from)
    {
        const size_t start = p_;
        if (++depth_ > 200)
            p_ = t_.size();
        Tree left = unary();
        for (;;) {
            const std::string op = peek();
            const int l = level(op);
            if (l < from || op.empty())
                break;
            ++p_;
            if (op == "?") {
                binary(0);
                if (peek() == ":")
                    ++p_;
                binary(0);
                left = with_text(make(Node::Unknown), start);
                continue;
            }
            Tree right = binary(l + 1);
            if (op == "&&") {
                left = make(Node::And, std::move(left), std::move(right));
            } else if (op == "||") {
                left = make(Node::Or, std::move(left), std::move(right));
            } else if (l == 6 || l == 7) {
                left = make(Node::Compare, std::move(left), std::move(right));
                left->text = op;
            } else if (left->type == Node::Number && right->type == Node::Number) {
                left->value = compute(op, left->value, right->value);
            } else {
                left = make(Node::Arithmetic, std::move(left), std::move(right));
                left->text = op;
            }
            left = with_text(std::move(left), start);
        }
        --depth_;
        return left;
    }

    // f(...), after the name
    void skip_call()
    {
        int open = 0;
        do {
            if (peek() == "(") ++open;
            if (peek() == ")") --open;
            ++p_;
        } while (open > 0 && p_ < t_.size());
    }

    Tree unary()
    {
        const size_t start = p_;
        Tree n = operand();
        return n->whole.empty() ? with_text(std::move(n), start) : std::move(n); // (A) is A
    }

    Tree operand()
    {
        const std::string w = peek();
        if (w.empty())
            return make(Node::Unknown);
        ++p_;
        if (w == "!")
            return make(Node::Not, unary());
        if (w == "-" || w == "+" || w == "~") {
            Tree n = unary();
            if (n->type != Node::Number)
                return make(Node::Unknown);
            n->value = w == "-" ? Value(0ull - static_cast<unsigned long long>(n->value)) : w == "~" ? ~n->value : n->value;
            return n;
        }
        if (w == "(") {
            Tree n = binary(0);
            if (peek() == ")")
                ++p_;
            return n;
        }
        if (w == "defined") {
            const bool paren = peek() == "(";
            p_ += paren;
            Tree n = make(Node::IsDefined);
            n->text = peek();
            ++p_;
            if (paren && peek() == ")")
                ++p_;
            return n;
        }
        if (std::isdigit(static_cast<unsigned char>(w[0]))) {
            Tree n = make(Node::Number);
            std::string digits = w;
            digits.erase(std::remove(digits.begin(), digits.end(), '\''), digits.end());
            const bool binary = digits[0] == '0' && digits.size() > 2 && (digits[1] == 'b' || digits[1] == 'B');
            n->value = Value(std::strtoull(digits.c_str() + (binary ? 2 : 0), nullptr, binary ? 2 : 0));
            return n;
        }
        if (!is_word(w[0]))
            return make(Node::Unknown);
        if (peek() == "(") {
            skip_call();
            return make(Node::Unknown);
        }
        if (w == "true" || w == "false") {
            Tree n = make(Node::Number);
            n->value = w == "true";
            return n;
        }
        Tree n = make(Node::Name);
        n->text = w;
        return n;
    }
};

Ways no_needs() { return Ways(1); }
Ways just(Need n) { return Ways(1, {std::move(n)}); }

// The value of an expression, nullopt if a part of it is unknown.
std::optional<Value> value_of(const Node& n, const MacroTable& now)
{
    if (n.type == Node::Unknown)
        return std::nullopt;
    if (n.type == Node::Number)
        return n.value;
    if (n.type == Node::Name || n.type == Node::IsDefined) {
        const MacroState s = now(n.text);
        if (n.type == Node::IsDefined)
            return s.defined;
        return s.defined ? s.number : 0;
    }
    const std::optional<Value> a = value_of(*n.a, now), b = n.b ? value_of(*n.b, now) : 0;
    if (!a || !b)
        return std::nullopt;
    if (n.type == Node::Not) return !*a;
    if (n.type == Node::And) return *a && *b;
    if (n.type == Node::Or) return *a || *b;
    if (n.type == Node::Arithmetic) return compute(n.text, *a, *b);
    if (n.text == "==") return *a == *b;
    if (n.text == "!=") return *a != *b;
    if (n.text == "<") return *a < *b;
    if (n.text == "<=") return *a <= *b;
    if (n.text == ">") return *a > *b;
    return *a >= *b;
}

void collect(const Node& n, std::vector<std::string>& names, std::vector<Value>& numbers)
{
    if (n.type == Node::Name && std::find(names.begin(), names.end(), n.text) == names.end())
        names.push_back(n.text);
    if (n.type == Node::Number && std::find(numbers.begin(), numbers.end(), n.value) == numbers.end())
        numbers.push_back(n.value);
    if (n.a)
        collect(*n.a, names, numbers);
    if (n.b)
        collect(*n.b, names, numbers);
}

// (ALIGN & (ALIGN - 1)) != 0 or SIZE * 10 > 10000: one macro moves, the others
// keep their values. The numbers in the expression say what to try.
Ways guess(const Node& n, bool want, const MacroTable& now)
{
    std::vector<std::string> names;
    std::vector<Value> numbers;
    collect(n, names, numbers);
    if (names.empty() || names.size() > 3 || numbers.size() > 4)
        return {{}};
    if (const auto v = value_of(n, now); v && (*v != 0) == want) {
        const MacroState s = now(names[0]);
        return s.defined && s.number ? just({names[0], Need::Eq, *s.number}) : no_needs();
    }
    for (auto& name : names)
        if (const MacroState s = now(name); names.size() > 1 && s.defined && s.number)
            numbers.push_back(*s.number);
    std::vector<Value> tries = {1, 0, 2, 3};
    for (Value a : numbers) {
        for (const char* op : {"+", "-", "*", "/", "<<"})
            for (Value b : numbers)
                for (Value d : {Value(0), Value(1), Value(-1)})
                    tries.push_back(compute("+", compute(op, a, b), d));
        for (Value d : {Value(0), Value(1), Value(-1)})
            tries.push_back(compute("+", a, d));
        tries.push_back(compute("<<", 1, a));
    }
    tries.push_back(-1);
    std::stable_sort(tries.begin() + 4, tries.end(), [](Value a, Value b) { return (a < 0) != (b < 0) ? a >= 0 : a >= 0 ? a < b : a > b; });
    Ways out;
    for (auto& name : names)
        for (Value t : tries) {
            const auto v = value_of(n, [&](const std::string& m) { return m == name ? MacroState{true, t} : now(m); });
            if (v && (*v != 0) == want) {
                out.push_back({Need{name, Need::Eq, t}});
                break;
            }
        }
    return out.empty() ? no_needs() : out;
}

Ways ways(const Node& n, bool want, const MacroTable& now, bool unclear)
{
    const Ways anything = unclear ? just({n.whole, Need::Unclear, want}) : no_needs();
    auto one = [](const std::string& name, Need::Op op, Value v = 0) { return Ways{{Need{name, op, v}}}; };
    auto either = [](Ways a, const Ways& b) {
        for (auto& w : b)
            if (a.size() < most_ways)
                a.push_back(w);
        return a;
    };
    switch (n.type) {
    case Node::Unknown: return anything;
    case Node::Number: return (n.value != 0) == want ? Ways{{}} : Ways{};
    case Node::Name: return one(n.text, want ? Need::True : Need::False);
    case Node::IsDefined: return one(n.text, want ? Need::Defined : Need::Undefined);
    case Node::Not: return ways(*n.a, !want, now, unclear);
    case Node::And: return want ? both(ways(*n.a, true, now, unclear), ways(*n.b, true, now, unclear)) : either(ways(*n.a, false, now, unclear), ways(*n.b, false, now, unclear));
    case Node::Or: return want ? either(ways(*n.a, true, now, unclear), ways(*n.b, true, now, unclear)) : both(ways(*n.a, false, now, unclear), ways(*n.b, false, now, unclear));
    case Node::Arithmetic: return now ? guess(n, want, now) : anything;
    case Node::Compare: break;
    }
    static const char* const text[] = {"==", "!=", "<", "<=", ">", ">="};
    static const Need::Op op[] = {Need::Eq, Need::Ne, Need::Lt, Need::Le, Need::Gt, Need::Ge};
    static const int mirrored[] = {0, 1, 4, 5, 2, 3}, opposite[] = {1, 0, 5, 4, 3, 2};
    int k = 0;
    while (k < 5 && n.text != text[k])
        ++k;
    const Node *a = n.a.get(), *b = n.b.get();
    if (a->type == Node::Number && b->type == Node::Name) {
        std::swap(a, b);
        k = mirrored[k];
    }
    if (!want)
        k = opposite[k];
    if (a->type == Node::Name && b->type == Node::Number)
        return one(a->text, op[k], b->value);
    if (!now)
        return anything;
    if (a->type != Node::Name || b->type != Node::Name)
        return guess(n, want, now);
    Ways out; // LEVEL == LEVEL_HIGH: either of them can move
    for (const int kind : {k, mirrored[k]}) {
        if (const MacroState other = now(b->text); !other.defined || other.number) {
            const Need n{a->text, op[kind], other.number.value_or(0)};
            if (holds(n, now(a->text)))
                return {{n}}; // it is so already
            out.push_back({n});
        }
        std::swap(a, b);
    }
    return out.empty() ? anything : out;
}

} // namespace

Ways solve(const std::string& cond, bool want, const MacroTable& now)
{
    return ways(*Parser(cond).parse(), want, now, false);
}

static Ways solve(const Branch& b, bool want, const MacroTable& now, bool unclear)
{
    const bool def = b.kind == "ifdef" || b.kind == "elifdef";
    if (!def && b.kind != "ifndef" && b.kind != "elifndef")
        return ways(*Parser(b.cond).parse(), want, now, unclear);
    const auto ids = identifiers(b.cond);
    if (ids.empty())
        return {{}};
    return {{Need{ids[0], def == want ? Need::Defined : Need::Undefined, 0}}};
}

Ways solve(const Branch& b, bool want, const MacroTable& now)
{
    return solve(b, want, now, false);
}

Ways solve_unclear(const Branch& b, bool want)
{
    return solve(b, want, {}, true);
}

Ways both(const Ways& a, const Ways& b)
{
    Ways out;
    for (auto& x : a)
        for (auto& y : b) {
            std::vector<Need> n = x;
            for (auto& need : y)
                if (std::find(n.begin(), n.end(), need) == n.end())
                    n.push_back(need);
            Settings unused;
            if (settle(n, unused) && out.size() < most_ways)
                out.push_back(std::move(n));
        }
    return out;
}

bool settle(const std::vector<Need>& needs, Settings& out)
{
    std::map<std::string, std::vector<Need>> by_name;
    for (auto& n : needs)
        by_name[n.name].push_back(n);
    for (auto& [name, list] : by_name) {
        if (list[0].op == Need::Unclear) {
            if (std::any_of(list.begin(), list.end(), [&](const Need& n) { return n.value != list[0].value; }))
                return false;
            continue;
        }
        const bool must = std::any_of(list.begin(), list.end(), [](const Need& n) { return n.op == Need::Defined; });
        std::vector<std::optional<Value>> tries;
        if (!must)
            tries.push_back(std::nullopt);
        for (Value v : {Value(1), Value(0)})
            tries.push_back(v);
        for (auto& n : list)
            if (n.op >= Need::Eq)
                for (Value d : {Value(0), Value(1), Value(-1)})
                    tries.push_back(Value(static_cast<unsigned long long>(n.value) + static_cast<unsigned long long>(d)));
        tries.push_back(-1); // X && X < 1
        auto fits = [&](const std::optional<Value>& v) {
            return std::all_of(list.begin(), list.end(), [&](const Need& n) { return holds(n, {v.has_value(), v}); });
        };
        auto it = std::find_if(tries.begin(), tries.end(), fits);
        if (it == tries.end())
            return false;
        out[name] = *it;
    }
    return true;
}

MacroState macro_state(const std::map<std::string, std::string>& bodies, const std::string& name)
{
    std::string n = name;
    for (int depth = 0; depth < 8; ++depth) {
        auto it = bodies.find(n);
        if (it == bodies.end())
            return depth ? MacroState{true, 0} : MacroState{};
        std::string t = it->second;
        while (t.size() > 1 && t.front() == '(' && t.back() == ')')
            t = t.substr(1, t.size() - 2);
        while (!t.empty() && t.back() == ' ')
            t.pop_back();
        if (t.empty())
            return {true, std::nullopt};
        char* end = nullptr;
        const Value v = Value(std::strtoull(t.c_str(), &end, 0));
        while (*end == 'u' || *end == 'U' || *end == 'l' || *end == 'L')
            ++end;
        if (std::isdigit(static_cast<unsigned char>(t[0])) || t[0] == '-')
            return {true, *end ? std::nullopt : std::optional<Value>(v)};
        if (!std::all_of(t.begin(), t.end(), is_word))
            return {true, std::nullopt};
        n = t;
    }
    return {true, std::nullopt};
}
